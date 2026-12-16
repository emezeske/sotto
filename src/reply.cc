#include "reply.h"

#include <algorithm>
#include <array>

namespace sotto {

namespace {

std::string_view Trim(std::string_view text) {
  const auto first = text.find_first_not_of(" \t\r");
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(" \t\r");
  return text.substr(first, last - first + 1);
}

// "•", "◦", "▪", "‣", "-", "*", or a number and "." or ")".
bool IsListMarker(std::string_view line) {
  constexpr auto kBullets = std::array<std::string_view, 6>{
      "\xE2\x80\xA2", "\xE2\x97\xA6", "\xE2\x96\xAA", "\xE2\x80\xA3", "-", "*"};
  if (std::ranges::find(kBullets, line) != kBullets.end()) {
    return true;
  }
  if (line.size() < 2 || (line.back() != '.' && line.back() != ')')) {
    return false;
  }
  return std::ranges::all_of(line.substr(0, line.size() - 1),
                             [](char c) { return c >= '0' && c <= '9'; });
}

}  // namespace

std::string WithoutControls(std::string_view selection,
                            const std::vector<std::string>& control_labels) {
  constexpr auto kObjectCharacter = std::string_view{"\xEF\xBF\xBC"};
  auto text = std::string{selection};
  for (auto at = text.find(kObjectCharacter); at != std::string::npos;
       at = text.find(kObjectCharacter, at)) {
    text.erase(at, kObjectCharacter.size());
  }
  auto kept = std::string{};
  auto blank_run = 0;
  auto rest = std::string_view{text};
  while (!rest.empty()) {
    const auto end = rest.find('\n');
    const auto line = rest.substr(0, end);
    rest = end == std::string_view::npos ? std::string_view{}
                                         : rest.substr(end + 1);
    const auto trimmed = Trim(line);
    const auto is_label =
        !trimmed.empty() &&
        std::ranges::find(control_labels, trimmed) != control_labels.end();
    if (is_label || IsListMarker(trimmed)) {
      continue;
    }
    blank_run = trimmed.empty() ? blank_run + 1 : 0;
    if (blank_run > 1) {
      continue;
    }
    kept += line;
    kept += '\n';
  }
  return kept;
}

std::string QuotedReply(std::string_view selection,
                        std::string_view reply,
                        bool follows_reply) {
  const auto separator = std::string{follows_reply ? "\n\n" : ""};
  const auto last = selection.find_last_not_of(" \t\r\n");
  if (last == std::string_view::npos) {
    return separator + std::string{reply};
  }
  const auto first = selection.find_first_not_of("\r\n");
  selection = selection.substr(first, last - first + 1);
  auto quoted = std::string{};
  while (true) {
    const auto end = selection.find('\n');
    auto line = selection.substr(0, end);
    if (line.ends_with('\r')) {
      line.remove_suffix(1);
    }
    quoted += line.empty() ? ">" : "> " + std::string{line};
    quoted += '\n';
    if (end == std::string_view::npos) {
      break;
    }
    selection.remove_prefix(end + 1);
  }
  return separator + quoted + "\n" + std::string{reply};
}

}  // namespace sotto
