#pragma once

#include <deque>
#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace sotto {

struct HistoryEntry {
  std::string app;
  std::string text;
  // Before the dictionary's replacements.
  std::string raw_text;
  const std::vector<float>* audio = nullptr;
  bool pasted = false;
  int segment_count = 0;
  double hold_milliseconds = 0;
  double finish_milliseconds = 0;
  double release_to_insert_milliseconds = 0;
};

// Every dictation, as a WAV in audio/ plus one line of history.jsonl: the
// material for evaluating models and for fine-tuning a cleanup model. Also
// keeps the latest texts for the tray menu, across restarts.
class History {
 public:
  static constexpr auto kRecentCount = size_t{10};

  // Loads the latest texts from history.jsonl.
  explicit History(std::filesystem::path directory);

  void Record(const HistoryEntry& entry);
  // The latest texts, newest first, at most kRecentCount.
  [[nodiscard]] const std::deque<std::string>& Recent() const {
    return recent_;
  }

 private:
  void LoadRecent();

  const std::filesystem::path directory_;
  std::deque<std::string> recent_;
};

// A JSON string literal, quotes included.
[[nodiscard]] std::string JsonString(std::string_view text);

// The string value of key in a one-line JSON object, as History writes them.
// Nothing if the key is missing or its value is not a well-formed string.
[[nodiscard]] std::optional<std::string> JsonStringField(std::string_view json,
                                                         std::string_view key);

}  // namespace sotto
