fn marker(text: &str) -> bool {
    matches!(text, "•" | "◦" | "▪" | "‣" | "-" | "*")
        || text
            .strip_suffix(['.', ')'])
            .is_some_and(|prefix| !prefix.is_empty() && prefix.bytes().all(|b| b.is_ascii_digit()))
}

pub fn without_controls(selection: &str, labels: &[String]) -> String {
    let mut result = String::new();
    let mut blank = false;
    for line in selection.replace('\u{fffc}', "").split_terminator('\n') {
        let trimmed = line.trim_ascii();
        if marker(trimmed) || (!trimmed.is_empty() && labels.iter().any(|label| label == trimmed)) {
            continue;
        }
        if blank && trimmed.is_empty() {
            continue;
        }
        blank = trimmed.is_empty();
        result.push_str(line);
        result.push('\n');
    }
    result
}

pub fn quoted(selection: &str, reply: &str, follows: bool) -> String {
    let mut result = if follows {
        String::from("\n\n")
    } else {
        String::new()
    };
    let selection = selection.trim_ascii_end().trim_start_matches(['\r', '\n']);
    if !selection.is_empty() {
        for line in selection.lines() {
            result.push('>');
            if !line.is_empty() {
                result.push(' ');
                result.push_str(line);
            }
            result.push('\n');
        }
        result.push('\n');
    }
    result.push_str(reply);
    result
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn labels_objects_and_bare_markers() {
        let labels = [
            "Copy response to clipboard".into(),
            "Bookmark response".into(),
        ];
        assert_eq!(
            without_controls(
                "Could you try it once more?\nCopy response to clipboard\nBookmark response\n\u{fffc}\n\u{fffc}\n",
                &labels
            ),
            "Could you try it once more?\n\n"
        );
        assert_eq!(without_controls("Done.\n•\n 3.\n", &[]), "Done.\n");
        for line in [
            "• First point\n2. Second\n",
            "Press Copy response to clipboard to copy.\n",
        ] {
            assert_eq!(without_controls(line, &labels), line);
        }
    }

    #[test]
    fn quote_preserves_line_breaks_and_indent() {
        assert_eq!(
            quoted("First line.\r\n\r\nSecond line.\r\n", "Agreed.", false),
            "> First line.\n>\n> Second line.\n\nAgreed."
        );
        for blank in ["", " \r\n\t"] {
            assert_eq!(quoted(blank, "Agreed.", false), "Agreed.");
        }
        assert_eq!(
            quoted("\n  if (x) {\n    y();\n  }\n", "Why?", false),
            ">   if (x) {\n>     y();\n>   }\n\nWhy?"
        );
        assert_eq!(
            [
                quoted("Claim one.", "Yes.", false),
                quoted("Claim two.", "No.", true),
                quoted("", "Also this.", true)
            ]
            .join(" "),
            "> Claim one.\n\nYes. \n\n> Claim two.\n\nNo. \n\nAlso this."
        );
    }
}
