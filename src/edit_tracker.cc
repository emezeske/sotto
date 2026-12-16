#include "edit_tracker.h"

#include <algorithm>
#include <cwctype>

namespace sotto {

namespace {

// Enough context to be unique in practice, short enough that edits near the
// dictation rarely touch it.
constexpr auto kAnchorCharacters = size_t{40};

bool IsAllSpace(const std::wstring& text) {
  return std::ranges::all_of(text,
                             [](wchar_t c) { return std::iswspace(c) != 0; });
}

// Lowercase runs of three or more letters or digits.
std::vector<std::wstring> Words(const std::wstring& text) {
  constexpr auto kShortestWord = size_t{3};
  auto words = std::vector<std::wstring>{};
  auto word = std::wstring{};
  for (const auto c : text + L' ') {
    if (std::iswalnum(c) != 0) {
      word += static_cast<wchar_t>(std::towlower(c));
      continue;
    }
    if (word.size() >= kShortestWord) {
      words.push_back(word);
    }
    word.clear();
  }
  return words;
}

std::wstring TrimSpace(const std::wstring& text) {
  const auto first = text.find_first_not_of(L" \t\r\n");
  if (first == std::wstring::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(L" \t\r\n");
  return text.substr(first, last - first + 1);
}

}  // namespace

bool EditTracker::Start(const std::wstring& reading,
                        const std::wstring& pasted) {
  if (pasted.empty()) {
    return false;
  }
  // The last occurrence: the paste is the newest text, usually at the end.
  const auto position = reading.rfind(pasted);
  if (position == std::wstring::npos) {
    return false;
  }
  const auto before_start = position - std::min(position, kAnchorCharacters);
  before_ = reading.substr(before_start, position - before_start);
  before_is_start_ = before_start == 0;
  const auto after_start = position + pasted.size();
  after_ = reading.substr(after_start, kAnchorCharacters);
  after_is_end_ = after_start + after_.size() == reading.size();
  // Only whitespace after a dictation at the end of the box (Sotto pastes a
  // trailing space) is no anchor: what the user types next replaces it.
  if (after_is_end_ && IsAllSpace(after_)) {
    after_.clear();
  }
  pasted_words_.clear();
  if (before_.empty() && after_.empty()) {
    pasted_words_ = Words(pasted);
  }
  return true;
}

std::optional<std::wstring> EditTracker::Find(
    const std::wstring& reading) const {
  // Checked first: when the dictation was all the box held, empty anchors
  // match anything, the empty box included.
  if (IsAllSpace(reading)) {
    return std::nullopt;
  }
  if (!pasted_words_.empty()) {
    const auto reading_words = Words(reading);
    const auto shares_a_word =
        std::ranges::any_of(reading_words, [this](const std::wstring& word) {
          return std::ranges::find(pasted_words_, word) != pasted_words_.end();
        });
    if (!shares_a_word) {
      return std::nullopt;
    }
  }
  auto begin = size_t{0};
  if (before_is_start_) {
    if (!reading.starts_with(before_)) {
      return std::nullopt;
    }
    begin = before_.size();
  } else {
    // The last occurrence, for the same reason Start() takes the last.
    const auto found = reading.rfind(before_);
    if (found == std::wstring::npos) {
      return std::nullopt;
    }
    begin = found + before_.size();
  }
  auto end = reading.size();
  if (after_is_end_ && !after_.empty()) {
    if (!reading.ends_with(after_)) {
      return std::nullopt;
    }
    end = reading.size() - after_.size();
  } else if (!after_.empty()) {
    end = reading.find(after_, begin);
  }
  if (end == std::wstring::npos || end < begin) {
    return std::nullopt;
  }
  return TrimSpace(reading.substr(begin, end - begin));
}

}  // namespace sotto
