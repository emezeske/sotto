use std::collections::HashSet;

#[derive(Debug)]
pub struct EditEntry {
    pub id: String,
    pub edited_text: String,
    pub kind: Option<&'static str>,
    pub end_reason: String,
    pub watched_seconds: f64,
}

fn words(text: &str) -> impl Iterator<Item = String> + '_ {
    text.split(|c: char| !c.is_alphanumeric())
        .filter(|word| !word.is_empty())
        .map(str::to_lowercase)
}

// Distinguish changed words from text added around the dictation. Each row
// holds the longest common subsequence for every prefix of the edited words.
pub fn classify(pasted: &str, edited: &str) -> &'static str {
    if pasted.split_whitespace().eq(edited.split_whitespace()) {
        return "unchanged";
    }
    let original: Vec<_> = words(pasted).collect();
    let changed: Vec<_> = words(edited).collect();
    if original == changed {
        return "restyled";
    }
    let mut lengths = vec![0; changed.len() + 1];
    for word in &original {
        let mut diagonal = 0;
        for (index, other) in changed.iter().enumerate() {
            let above = lengths[index + 1];
            lengths[index + 1] = if word == other {
                diagonal + 1
            } else {
                lengths[index].max(above)
            };
            diagonal = above;
        }
    }
    let kept = lengths[changed.len()];
    if kept == original.len() {
        "added"
    } else if kept * 2 >= original.len() {
        "corrected"
    } else {
        "rewritten"
    }
}

fn distinctive_words(text: &str) -> impl Iterator<Item = String> + '_ {
    words(text).filter(|word| word.chars().count() >= 3)
}

// Keep short anchors rather than a copy of the user's entire text box.
// Never include the anchors themselves in the recorded edit.
pub struct Tracker {
    before: String,
    after: String,
    at_start: bool,
    at_end: bool,
    distinctive: HashSet<String>,
}

impl Tracker {
    pub fn start(reading: &str, pasted: &str) -> Option<Self> {
        if pasted.is_empty() {
            return None;
        }
        // The newest occurrence is usually at the end of the box.
        let (prefix, suffix) = reading.rsplit_once(pasted)?;
        const ANCHOR: usize = 40;
        let left = prefix
            .char_indices()
            .rev()
            .nth(ANCHOR - 1)
            .map_or(0, |(i, _)| i);
        let right = suffix
            .char_indices()
            .nth(ANCHOR)
            .map_or(suffix.len(), |(i, _)| i);
        let before = &prefix[left..];
        let mut after = &suffix[..right];
        // The next word commonly replaces Sotto's trailing space.
        if right == suffix.len() && after.trim().is_empty() {
            after = "";
        }
        let mut distinctive: HashSet<String> = if before.is_empty() && after.is_empty() {
            distinctive_words(pasted).collect()
        } else {
            HashSet::new()
        };
        // A short reply like "OK" still needs an anchor. Otherwise a
        // placeholder or the next message becomes the entire recorded edit.
        if before.is_empty() && after.is_empty() && distinctive.is_empty() {
            distinctive.extend(words(pasted));
            if distinctive.is_empty() {
                return None;
            }
        }
        Some(Self {
            before: before.into(),
            after: after.into(),
            at_start: left == 0,
            at_end: right == suffix.len(),
            distinctive,
        })
    }

    pub fn find<'a>(&self, reading: &'a str) -> Option<&'a str> {
        // An empty chat box can report its placeholder as its value.
        if reading.trim().is_empty()
            || (!self.distinctive.is_empty()
                && !words(reading).any(|word| self.distinctive.contains(&word)))
        {
            return None;
        }
        let rest = if self.at_start {
            reading.strip_prefix(&self.before)?
        } else {
            reading.rsplit_once(&self.before)?.1
        };
        let span = if self.at_end {
            rest.strip_suffix(&self.after)?
        } else {
            rest.split_once(&self.after)?.0
        };
        Some(span.trim())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn records_only_the_inner_span() {
        let tracker = Tracker::start(
            "Dear Sam, the meating is at noon. Thanks",
            "the meating is at noon.",
        )
        .unwrap();
        assert_eq!(
            tracker.find("Dear Sam, the meeting is at 1 pm. Thanks"),
            Some("the meeting is at 1 pm.")
        );
        assert_eq!(
            tracker.find("Dear Sam, the meating is at noon. Thanks"),
            Some("the meating is at noon.")
        );
        assert_eq!(tracker.find(""), None);
        assert_eq!(tracker.find("Something else entirely"), None);
        assert!(Tracker::start("some other text", "dictated").is_none());
        assert!(Tracker::start("some other text", "").is_none());
    }

    #[test]
    fn distant_edits_and_multibyte_characters_preserve_anchors() {
        let context = "🌲".repeat(100);
        let original = format!("{context} context. Dictated words. tail {context}");
        let tracker = Tracker::start(&original, "Dictated words.").unwrap();
        assert_eq!(
            tracker.find(&format!(
                "NEW {context} context. Dictated word. tail {context} NEW"
            )),
            Some("Dictated word.")
        );
    }

    #[test]
    fn short_anchors_must_stay_at_the_ends() {
        let tracker = Tracker::start("Hi dictated. Bye", "dictated.").unwrap();
        assert_eq!(tracker.find("Oh. Hi dictated. Bye"), None);
        assert_eq!(
            tracker.find("Hi dictated, edited. Bye"),
            Some("dictated, edited.")
        );
        assert_eq!(tracker.find("Hi dictated. Bye!"), None);
    }

    #[test]
    fn trailing_space_is_replaceable_and_the_last_occurrence_wins() {
        let tracker = Tracker::start("dictated: dictated ", "dictated").unwrap();
        assert_eq!(
            tracker.find("dictated: dictated and typed"),
            Some("dictated and typed")
        );
    }

    #[test]
    fn short_dictations_do_not_claim_the_next_message() {
        let tracker = Tracker::start("OK. ", "OK.").unwrap();
        assert_eq!(tracker.find("OK, go ahead."), Some("OK, go ahead."));
        assert_eq!(tracker.find("Queue another message..."), None);
        assert_eq!(tracker.find("Private new message"), None);
    }

    #[test]
    fn whole_box_distinguishes_a_correction_from_a_placeholder() {
        let tracker = Tracker::start("Only this. ", "Only this.").unwrap();
        assert_eq!(
            tracker.find("Only this, fixed. "),
            Some("Only this, fixed.")
        );
        for cleared in ["", "\r\n", "Queue another message…"] {
            assert!(tracker.find(cleared).is_none());
        }
        let tracker =
            Tracker::start("Please rebase onto main. ", "Please rebase onto main.").unwrap();
        assert_eq!(
            tracker.find("Please rebase onto main first."),
            Some("Please rebase onto main first.")
        );
    }

    #[test]
    fn classifies_changes_with_word_order_and_repetition() {
        for (pasted, edited, expected) in [
            ("See you soon. ", "See you soon.", "unchanged"),
            ("see you soon.", "See you soon!", "restyled"),
            (
                "The build failed. ",
                "The build failed, what a pain!",
                "added",
            ),
            ("Run the tests. ", "Run the tests.woul", "added"),
            (
                "open the settings file",
                "please open the UserPresets settings file",
                "added",
            ),
            (
                "the meating is at noon",
                "the meeting is at noon",
                "corrected",
            ),
            (
                "I think um we should go",
                "I think we should go",
                "corrected",
            ),
            (
                "let us meet on Tuesday at noon",
                "Queue another message...",
                "rewritten",
            ),
            ("two two", "two", "corrected"),
            ("one two three", "three two one", "rewritten"),
        ] {
            assert_eq!(classify(pasted, edited), expected, "{edited}");
        }
    }
}
