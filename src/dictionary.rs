use std::{cmp::Reverse, collections::HashMap, fs, path::Path};

#[derive(Default, Clone)]
pub struct Dictionary {
    terms: Vec<String>,
    replacements: Vec<(String, String)>,
    contextual: Vec<(String, String)>,
}

fn word(byte: u8) -> bool {
    byte.is_ascii_alphanumeric() || !byte.is_ascii()
}

fn matches_prefix(rest: &str, phrase: &str) -> bool {
    rest.get(..phrase.len())
        .is_some_and(|head| head.eq_ignore_ascii_case(phrase))
        && (!word(phrase.as_bytes()[phrase.len() - 1])
            || !rest
                .as_bytes()
                .get(phrase.len())
                .is_some_and(|&byte| word(byte)))
}

impl Dictionary {
    pub fn parse(text: &str) -> Self {
        let mut result = Self::default();
        for (index, line) in text.lines().enumerate() {
            let line = line.trim_ascii();
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            let (term, errors) = line.split_once("<-").unwrap_or((line, ""));
            let term = term.trim_ascii();
            if term.is_empty() {
                crate::log!("Dictionary: line {} has no term", index + 1);
                continue;
            }
            result.terms.push(term.to_owned());
            for error in errors
                .split(',')
                .map(str::trim_ascii)
                .filter(|item| !item.is_empty())
            {
                result.replacements.push((error.into(), term.into()));
            }
        }
        result
            .replacements
            .sort_by_key(|(error, _)| Reverse(error.len()));
        result
    }

    pub fn reload(&mut self, path: Option<&Path>) {
        if let Some(path) = path {
            // Keep the last readable copy if a save is still in progress.
            match fs::read_to_string(path) {
                Ok(text) => *self = Self::parse(&text),
                Err(error) => crate::log!("Dictionary: cannot read {}: {error}", path.display()),
            }
        }
    }

    // Check the actual transcript. An alias like "open git" can overlap
    // a personal correction for "git hub" even though neither contains the other.
    fn personal_spans<'a>(
        &'a self,
        text: &'a str,
    ) -> impl Iterator<Item = std::ops::Range<usize>> + Clone {
        text.char_indices()
            .filter(|&(at, _)| at == 0 || !word(text.as_bytes()[at - 1]))
            .flat_map(move |(at, _)| {
                self.terms
                    .iter()
                    .chain(self.replacements.iter().map(|(from, _)| from))
                    .filter(move |phrase| matches_prefix(&text[at..], phrase))
                    .map(move |phrase| at..at + phrase.len())
            })
    }

    pub fn apply(&self, text: &str) -> String {
        let mut personal = self.personal_spans(text).peekable();
        let mut allowed = |start: usize, error: &str, term: &str| {
            while personal.next_if(|span| span.end <= start).is_some() {}
            let end = start + error.len();
            if personal.peek().is_none_or(|span| span.start >= end) {
                return true;
            }
            // An already punctuated filename can take its personal case,
            // provided that it overlaps no other personal phrase.
            term.eq_ignore_ascii_case(error)
                && !term.contains(' ')
                && term
                    .rsplit_once('.')
                    .is_some_and(|(stem, extension)| !stem.is_empty() && !extension.is_empty())
                && personal
                    .clone()
                    .take_while(|span| span.start < end)
                    .all(|span| span == (start..end))
        };
        let mut result = String::with_capacity(text.len());
        let mut at = 0;
        while at < text.len() {
            let rest = &text[at..];
            // Apostrophes are boundaries, so possessives keep their suffix.
            if (at == 0 || !word(text.as_bytes()[at - 1]))
                && let Some((error, term)) = self
                    .replacements
                    .iter()
                    .find(|(error, _)| matches_prefix(rest, error))
                    .or_else(|| {
                        self.contextual.iter().find(|(error, term)| {
                            matches_prefix(rest, error) && allowed(at, error, term)
                        })
                    })
            {
                result.push_str(term);
                at += error.len();
                continue;
            }
            let next = rest.chars().next().unwrap();
            result.push(next);
            at += next.len_utf8();
        }
        result
    }

    // Project lines may add recognition hints and explicit corrections for
    // this utterance. Only plain words reach the per-stream scoring syntax.
    pub fn context(&mut self, lines: &[String], tokens: &str) -> String {
        let mut extra = Self::default();
        let mut replacements = HashMap::new();
        let valid = |s: &str| {
            !s.is_empty()
                && s.len() <= 64
                && s.chars().any(char::is_alphabetic)
                && s.chars().all(|c| c.is_alphanumeric() || " ._-".contains(c))
        };
        for line in lines.iter().take(256) {
            if line.len() > 192 || line.chars().any(char::is_control) {
                continue;
            }
            let (term, errors) = line.split_once("<-").unwrap_or((line, ""));
            let term = term.trim();
            if !valid(term) {
                continue;
            }
            // An existing hotword can still have a new spoken form in
            // context, e.g. "agents dot md". Keep the owner's spelling.
            let spelling = self.terms.iter().find(|t| t.eq_ignore_ascii_case(term));
            if spelling.is_none() && !extra.terms.iter().any(|t| t.eq_ignore_ascii_case(term)) {
                extra.terms.push(term.to_owned());
            }
            let term = spelling.map_or(term, String::as_str);
            for error in errors.split(',').map(str::trim).filter(|e| valid(e)) {
                // Two spellings for the same spoken phrase cancel out.
                replacements
                    .entry(error.to_ascii_lowercase())
                    .and_modify(|known| {
                        if *known != Some(term) {
                            *known = None;
                        }
                    })
                    .or_insert(Some(term));
            }
        }
        self.contextual = replacements
            .into_iter()
            .filter_map(|(error, term)| Some((error, term?.to_owned())))
            .collect();
        self.contextual
            .sort_by_key(|(error, _)| Reverse(error.len()));
        extra
            .hotwords(tokens)
            .0
            .lines()
            .collect::<Vec<_>>()
            .join("/")
    }

    pub fn hotwords(&self, tokens: &str) -> (String, usize) {
        let ids = tokens
            .lines()
            .filter(|line| !line.starts_with('<'))
            .filter_map(|line| {
                let (piece, id) = line.rsplit_once(' ')?;
                Some((piece, id.parse::<usize>().ok()?))
            })
            .collect::<HashMap<_, _>>();
        let mut result = String::new();
        let mut excluded = 0;
        for term in &self.terms {
            let pieces = term
                .split_ascii_whitespace()
                .map(|word| split_word(word, &ids))
                .collect::<Option<Vec<_>>>();
            if !term.contains(':')
                && let Some(words) = pieces
            {
                result.push_str(&words.join(" "));
                result.push('\n');
            } else {
                excluded += 1;
            }
        }
        (result, excluded)
    }
}

// SentencePiece BPE merges the earliest learned pair first, unlike
// maximizing the sum of scores across all possible tokenizations.
fn split_word(word: &str, ids: &HashMap<&str, usize>) -> Option<String> {
    let mut pieces = std::iter::once('▁')
        .chain(word.chars())
        .map(|c| c.to_string())
        .collect::<Vec<_>>();
    while let Some((index, _)) = pieces
        .windows(2)
        .enumerate()
        .filter_map(|(i, pair)| ids.get(pair.concat().as_str()).map(|id| (i, *id)))
        .min_by_key(|(_, id)| *id)
    {
        let suffix = pieces.remove(index + 1);
        pieces[index].push_str(&suffix);
    }
    pieces
        .iter()
        .all(|piece| ids.contains_key(piece.as_str()))
        .then(|| pieces.join(" "))
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn project_phrases_do_not_consume_personal_terms_or_corrections() {
        let mut dictionary = Dictionary::parse("Deck <- dek\nParakeet <- para keet");
        dictionary.context(&["Wrong <- deck app, open dek, para keet model".into()], "");
        assert_eq!(
            dictionary.apply("Deck app, open dek, para keet model"),
            "Deck app, open Deck, Parakeet model"
        );
    }

    #[test]
    fn contextual_hints_cannot_override_personal_or_inject_scores() {
        let mut dictionary = Dictionary::parse("Deck <- dek");
        let hints = dictionary.context(
            &[
                "Sotto <- sotto voice".into(),
                "overwrite <- dek".into(),
                "bad/term:12".into(),
                "A <- shared".into(),
                "B <- shared".into(),
            ],
            "▁ 1\nS 2\no 3\nt 4",
        );
        assert_eq!(
            dictionary.apply("dek sotto voice shared"),
            "Deck Sotto shared"
        );
        assert_eq!(hints, "▁ S o t t o");
    }

    #[test]
    fn contextual_aliases_cannot_replace_part_of_a_personal_phrase() {
        let mut dictionary = Dictionary::parse("AGENTS.md\nGitHub <- git hub\nFoo Bar");
        dictionary.context(
            &[
                "agents.md <- agents".into(),
                "OpenGit <- open git".into(),
                "Bar.rs <- bar dot rs".into(),
                "NewFoo <- new foo".into(),
                "Nu <- new".into(),
            ],
            "",
        );
        assert_eq!(
            dictionary.apply("Open AGENTS.md, open git hub, new Foo Bar dot rs"),
            "Open AGENTS.md, open GitHub, Nu Foo Bar dot rs"
        );
        assert_eq!(
            dictionary.apply("agents, open git repo, other bar dot rs"),
            "AGENTS.md, OpenGit repo, other Bar.rs"
        );
    }

    #[test]
    fn exact_filename_alias_restores_only_the_personal_spelling() {
        let personal =
            Dictionary::parse("AGENTS.md\nDeck\nMy AGENTS.md\nAGENTS.md guide\nDr. Smith\nA.M.");
        let mut session = personal.clone();
        let hints = [
            "agents.MD <- AGENTS dot md, AGENTS.md".into(),
            "Deck <- Deck".into(),
            "Dr. Smith <- dr. smith".into(),
            "A.M. <- a.m.".into(),
        ];
        session.context(&hints, "");
        assert_eq!(
            session.apply("See agents.md, agents dot md, deck."),
            "See AGENTS.md, AGENTS.md, deck."
        );
        assert_eq!(
            session.apply("My agents.md, agents.md guide"),
            "My agents.md, agents.md guide"
        );
        assert_eq!(personal.apply("agents.md"), "agents.md");
        assert_eq!(session.apply("dr. smith a.m."), "dr. smith a.m.");

        let mut conflict = Dictionary::parse("AGENTS.md\nMarkdown <- md");
        conflict.context(&hints, "");
        assert_eq!(conflict.apply("agents.md"), "agents.Markdown");
    }

    #[test]
    fn file_spellings_are_local_and_respect_personal_terms() {
        let personal = Dictionary::parse("AGENTS.md\nDeck <- dek");
        let mut session = personal.clone();
        let mut hints = vec![String::from("Noise"); 252];
        hints.extend([
            "agents.md <- agents dot md".into(),
            "Deck.rs <- deck dot rs, dek dot rs".into(),
            "Main.rs <- main dot rs".into(),
            "main.rs <- Main dot RS".into(),
        ]);
        hints.push("Late.rs <- late dot rs".into());
        let tokens =
            fs::read_to_string(crate::speech::Config::default().model.join("tokens.txt")).unwrap();
        assert_eq!(session.context(&hints, &tokens).split('/').count(), 3);
        assert_eq!(
            session.apply("Agents dot MD, main dot rs. late dot rs"),
            "AGENTS.md, main dot rs. late dot rs"
        );
        assert_eq!(
            session.apply("deck dot rs dek dot rs"),
            "deck dot rs Deck dot rs"
        );
        assert_eq!(personal.apply("agents dot md"), "agents dot md");
    }

    #[test]
    fn whole_words_longest_first() {
        let dictionary = Dictionary::parse(
            "# Comment\nParakeet <- Parakit, Paraket\nGitHub <- Git Hub, git hub\nEWI <- Iwi\nMarkdown\n\n  Silero   <-  Cilero ,  , cilero's\n",
        );
        assert_eq!(dictionary.terms.len(), 5);
        assert!(Dictionary::parse("").terms.is_empty());
        for (from, to) in [
            ("parakit and PARAKET.", "Parakeet and Parakeet."),
            ("Ask Cilero.", "Ask Silero."),
            ("Kiwis and Iwiland", "Kiwis and Iwiland"),
            ("An Iwi, then Iwis.", "An EWI, then Iwis."),
            ("Parakit's UI (Parakit)!", "Parakeet's UI (Parakeet)!"),
            ("cilero's API", "Silero API"),
            ("the Git Hub query", "the GitHub query"),
            ("caféIwi, Iwi2", "caféIwi, Iwi2"),
            ("", ""),
        ] {
            assert_eq!(dictionary.apply(from), to);
        }
    }
    #[test]
    fn reload_at_utterance_boundaries() {
        let directory = tempfile::tempdir().unwrap();
        let path = directory.path().join("dictionary.txt");
        let mut dictionary = Dictionary::default();
        dictionary.reload(Some(&path));
        assert_eq!(dictionary.apply("Parakit"), "Parakit");
        fs::write(&path, "Parakeet <- Parakit\n").unwrap();
        dictionary.reload(Some(&path));
        fs::write(&path, "Sotto <- Soto\n").unwrap();
        assert_eq!(dictionary.apply("Parakit"), "Parakeet");
        dictionary.reload(Some(&path));
        assert_eq!(dictionary.apply("Parakit Soto"), "Parakit Sotto");
        fs::remove_file(&path).unwrap();
        dictionary.reload(Some(&path));
        assert_eq!(dictionary.apply("Soto"), "Sotto");
    }

    #[test]
    fn parakeet_pieces_and_exclusions() {
        let tokens =
            fs::read_to_string(crate::speech::Config::default().model.join("tokens.txt")).unwrap();
        let dictionary = Dictionary::parse(
            "Fable\nFirestore\nLighthouse\nsomething\nEvan Mezeske\nC++\nmoiré\na:b\ndB/oct",
        );
        assert_eq!(dictionary.hotwords(&tokens),("▁F able\n▁F ire st ore\n▁L ight h ou se\n▁something\n▁E v an ▁M e z es ke\n▁mo ir é\n▁d B / o ct\n".into(),2));
    }
}
