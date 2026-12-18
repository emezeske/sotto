use std::{cmp::Reverse, collections::HashMap, fs, path::Path};

#[derive(Default, Clone)]
pub struct Dictionary {
    terms: Vec<String>,
    replacements: Vec<(String, String)>,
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

    pub fn apply(&self, text: &str) -> String {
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
        let mut replacements = Vec::new();
        let valid = |s: &str| {
            !s.is_empty()
                && s.len() <= 64
                && s.chars().any(char::is_alphabetic)
                && s.chars().all(|c| c.is_alphanumeric() || " ._-".contains(c))
        };
        for line in lines.iter().take(64) {
            if line.len() > 192 || line.chars().any(char::is_control) {
                continue;
            }
            let (term, errors) = line.split_once("<-").unwrap_or((line, ""));
            let term = term.trim();
            if !valid(term)
                || self
                    .terms
                    .iter()
                    .chain(&extra.terms)
                    .any(|t| t.eq_ignore_ascii_case(term))
            {
                continue;
            }
            extra.terms.push(term.to_owned());
            for error in errors.split(',').map(str::trim).filter(|e| valid(e)) {
                // A longer project phrase must not win over a personal
                // name or a correction inside the phrase.
                if !error.char_indices().any(|(at, _)| {
                    (at == 0 || !word(error.as_bytes()[at - 1]))
                        && self
                            .terms
                            .iter()
                            .chain(self.replacements.iter().map(|(from, _)| from))
                            .any(|phrase| matches_prefix(&error[at..], phrase))
                }) {
                    replacements.push((error.to_owned(), term.to_owned()));
                }
            }
        }
        for (error, term) in &replacements {
            if !replacements
                .iter()
                .any(|(other, t)| error.eq_ignore_ascii_case(other) && t != term)
            {
                self.replacements.push((error.clone(), term.clone()));
            }
        }
        self.replacements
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
