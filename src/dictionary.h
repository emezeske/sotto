#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sotto {

// The vocabulary in dictionary.txt: terms spelled as they should be written,
// each with the ways the recognizer has been heard to spell it. Apply()
// replaces those mishearings with the term.
//
// A line is a term, optionally followed by `<-` and its mishearings,
// comma-separated. Lines starting with # are comments.
class Dictionary {
 public:
  Dictionary() = default;
  // Problems with the file are logged; the result holds what could be read.
  [[nodiscard]] static Dictionary Parse(std::string_view text);
  [[nodiscard]] static Dictionary Load(const std::filesystem::path& path);

  // Replaces each mishearing that stands as whole words, ignoring ASCII
  // case, with its term. Where mishearings overlap, the longest wins.
  [[nodiscard]] std::string Apply(std::string_view text) const;

  [[nodiscard]] size_t TermCount() const { return terms_.size(); }
  // In file order.
  [[nodiscard]] const std::vector<std::string>& Terms() const { return terms_; }

 private:
  // Mishearing and term, longest mishearing first.
  std::vector<std::pair<std::string, std::string>> replacements_;
  std::vector<std::string> terms_;
};

// A Dictionary that rereads its file when the file changes, so edits take
// effect on the next dictation. Not thread-safe.
class DictionaryFile {
 public:
  explicit DictionaryFile(std::filesystem::path path);

  // The dictionary, reloaded first if the file changed since the last call.
  [[nodiscard]] const Dictionary& Current();

 private:
  const std::filesystem::path path_;
  std::filesystem::file_time_type loaded_time_;
  bool reported_unreadable_ = false;
  Dictionary dictionary_;
};

}  // namespace sotto
