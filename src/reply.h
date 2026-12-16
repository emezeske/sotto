#pragma once

#include <string>
#include <string_view>
#include <vector>

namespace sotto {

// Selected text without what controls inside it contributed: a web page
// lets a selection run over buttons and icons, which UI Automation gives as
// their labels on lines of their own and as U+FFFC object characters. Lines
// that are only a control's label are dropped, the object characters
// removed, and the blank lines left behind collapsed. So are lines that are
// only a list marker ("•", "3."): a selection that ends where the next list
// item begins picks up its marker.
[[nodiscard]] std::string WithoutControls(
    std::string_view selection, const std::vector<std::string>& control_labels);

// The selected text as a Markdown quote, a blank line, then the reply; just
// the reply when nothing (or only whitespace) was selected. A reply that
// follows another in the same text box starts with a blank line, so each
// quote and its answer make a pair of paragraphs.
[[nodiscard]] std::string QuotedReply(std::string_view selection,
                                      std::string_view reply,
                                      bool follows_reply);

}  // namespace sotto
