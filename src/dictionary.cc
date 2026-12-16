#include "dictionary.h"

#include <algorithm>
#include <fstream>
#include <iterator>
#include <system_error>

#include "log.h"

namespace sotto {

namespace {

constexpr auto kMishearingsMarker = std::string_view{"<-"};

std::string_view Trim(std::string_view text) {
  const auto first = text.find_first_not_of(" \t\r");
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(" \t\r");
  return text.substr(first, last - first + 1);
}

char LowerAscii(char c) {
  return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c;
}

// Letters, digits and any byte of a multi-byte UTF-8 character continue a
// word; everything else (spaces, punctuation, apostrophes) ends one, so a
// mishearing followed by "'s" is still replaced.
bool IsWordCharacter(char c) {
  const auto byte = static_cast<unsigned char>(c);
  return (byte >= 'a' && byte <= 'z') || (byte >= 'A' && byte <= 'Z') ||
         (byte >= '0' && byte <= '9') || byte >= 0x80;
}

bool MatchesAt(std::string_view text, size_t position, std::string_view word) {
  if (position + word.size() > text.size()) {
    return false;
  }
  for (auto index = size_t{0}; index < word.size(); ++index) {
    if (LowerAscii(text[position + index]) != LowerAscii(word[index])) {
      return false;
    }
  }
  const auto end = position + word.size();
  return end == text.size() || !IsWordCharacter(text[end]) ||
         !IsWordCharacter(word.back());
}

}  // namespace

Dictionary Dictionary::Parse(std::string_view text) {
  auto dictionary = Dictionary{};
  auto line_start = size_t{0};
  auto line_number = 0;
  while (line_start <= text.size()) {
    auto line_end = text.find('\n', line_start);
    if (line_end == std::string_view::npos) {
      line_end = text.size();
    }
    ++line_number;
    const auto line = Trim(text.substr(line_start, line_end - line_start));
    line_start = line_end + 1;
    if (line.empty() || line.front() == '#') {
      continue;
    }
    const auto marker = line.find(kMishearingsMarker);
    const auto term = Trim(line.substr(0, marker));
    if (term.empty()) {
      Log("Dictionary: line {} has no term", line_number);
      continue;
    }
    dictionary.terms_.emplace_back(term);
    if (marker == std::string_view::npos) {
      continue;
    }
    auto rest = line.substr(marker + kMishearingsMarker.size());
    while (!rest.empty()) {
      const auto comma = rest.find(',');
      const auto mishearing = Trim(rest.substr(0, comma));
      if (!mishearing.empty()) {
        dictionary.replacements_.emplace_back(mishearing, term);
      }
      rest = comma == std::string_view::npos ? std::string_view{}
                                             : rest.substr(comma + 1);
    }
  }
  std::ranges::stable_sort(dictionary.replacements_,
                           [](const auto& left, const auto& right) {
                             return left.first.size() > right.first.size();
                           });
  return dictionary;
}

Dictionary Dictionary::Load(const std::filesystem::path& path) {
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream) {
    Log("Dictionary: cannot open {}; no replacements", path.string());
    return {};
  }
  const auto text = std::string(std::istreambuf_iterator<char>{stream},
                                std::istreambuf_iterator<char>{});
  auto dictionary = Parse(text);
  Log("Dictionary: {} terms, {} mishearings from {}", dictionary.TermCount(),
      dictionary.replacements_.size(), path.string());
  return dictionary;
}

std::string Dictionary::Apply(std::string_view text) const {
  auto result = std::string{};
  result.reserve(text.size());
  auto position = size_t{0};
  while (position < text.size()) {
    const auto at_word_start =
        position == 0 || !IsWordCharacter(text[position - 1]);
    auto replaced = false;
    if (at_word_start) {
      for (const auto& [mishearing, term] : replacements_) {
        if (MatchesAt(text, position, mishearing)) {
          result += term;
          position += mishearing.size();
          replaced = true;
          break;
        }
      }
    }
    if (!replaced) {
      result += text[position];
      ++position;
    }
  }
  return result;
}

DictionaryFile::DictionaryFile(std::filesystem::path path)
    : path_(std::move(path)) {}

const Dictionary& DictionaryFile::Current() {
  auto error = std::error_code{};
  const auto write_time = std::filesystem::last_write_time(path_, error);
  if (error) {
    // Missing or unreadable: keep whatever was loaded before, if anything.
    if (!reported_unreadable_) {
      Log("Dictionary: cannot read {}: {}", path_.string(), error.message());
      reported_unreadable_ = true;
    }
    return dictionary_;
  }
  reported_unreadable_ = false;
  if (write_time != loaded_time_) {
    loaded_time_ = write_time;
    dictionary_ = Dictionary::Load(path_);
  }
  return dictionary_;
}

}  // namespace sotto
