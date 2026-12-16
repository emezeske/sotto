#pragma once

#include <chrono>
#include <condition_variable>
#include <deque>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#include "edit_tracker.h"

namespace sotto {

struct HistoryEntry {
  std::string app;
  std::string text;
  // Before the dictionary's replacements.
  std::string raw_text;
  const std::vector<float>* audio = nullptr;
  bool pasted = false;
  // Enter was pressed after the paste, sending it.
  bool pressed_enter = false;
  int segment_count = 0;
  double hold_milliseconds = 0;
  double finish_milliseconds = 0;
  double release_to_insert_milliseconds = 0;
};

// What the user did to a pasted dictation, from watching the text box.
struct EditEntry {
  // The dictation's id, as Record() returned it.
  std::string id;
  // The dictated text as the user left it.
  std::string edited_text;
  // Nothing when the paste was never found in the text box.
  std::optional<EditKind> kind;
  // What ended the watch: "next dictation", "emptied", "focus moved",
  // "timeout", "text lost", "anchors lost" or "paste not found".
  std::string end_reason;
  double watched_seconds = 0;
};

// Every dictation, kept forever: its audio as Opus in audio/, one line of
// history.jsonl, and what the user then did to it in edits.jsonl. The
// material for evaluating and improving recognition. Files are written on a
// thread of its own, so a slow disk never holds up the UI thread. Also keeps
// the latest texts for the tray menu, across restarts. Not thread-safe:
// call from one thread.
class History {
 public:
  static constexpr auto kRecentCount = size_t{10};

  // Loads the latest texts from history.jsonl.
  explicit History(std::filesystem::path directory);
  // Writes everything recorded first.
  ~History();

  History(const History&) = delete;
  History& operator=(const History&) = delete;
  History(History&&) = delete;
  History& operator=(History&&) = delete;

  // Returns the dictation's id, for RecordEdit().
  std::string Record(const HistoryEntry& entry);
  void RecordEdit(const EditEntry& entry);
  // Waits, for at most timeout, until everything recorded so far is on
  // disk; whether it is.
  bool Flush(std::chrono::milliseconds timeout);
  // The latest texts, newest first, at most kRecentCount.
  [[nodiscard]] const std::deque<std::string>& Recent() const {
    return recent_;
  }

 private:
  struct Write {
    // Appended to this file.
    std::string file;
    std::string line;
    // Encoded to this path, if it is not empty.
    std::filesystem::path audio_path;
    std::vector<float> audio;
  };

  void LoadRecent();
  void Enqueue(Write write);
  void Run();

  const std::filesystem::path directory_;
  std::deque<std::string> recent_;

  std::mutex mutex_;
  std::condition_variable changed_;
  std::deque<Write> writes_;
  bool writing_ = false;
  bool stopping_ = false;

  // Declared last: members are destroyed in reverse order, and the writer
  // uses every member above until the destructor has joined it.
  std::thread writer_;
};

// A JSON string literal, quotes included.
[[nodiscard]] std::string JsonString(std::string_view text);

// The string value of key in a one-line JSON object, as History writes them.
// Nothing if the key is missing or its value is not a well-formed string.
[[nodiscard]] std::optional<std::string> JsonStringField(std::string_view json,
                                                         std::string_view key);

}  // namespace sotto
