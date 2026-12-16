#pragma once

#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <utility>

#include "history.h"

namespace sotto {

enum class FocusKind {
  // UI Automation could not tell.
  kUnknown,
  kTextInput,
  // Something that would ignore a paste: the desktop, a list, a button.
  kNotTextInput,
};

struct FocusVerdict {
  FocusKind kind = FocusKind::kUnknown;
  // What was focused, for the log: its control type and window class.
  std::string description;
  // Where the user is typing, in screen coordinates: the caret if it could
  // be found, else the line it is on, else a text box that is not much
  // taller than a few lines.
  std::optional<RECT> anchor;
};

// Asks UI Automation, on a thread of its own, whether the focused element
// takes text and where its caret is, and watches a text box after a paste to
// learn what the user changed. UI Automation calls into the focused app's
// process and can stall on a hung app, so it stays off the UI thread and runs
// with timeouts.
class FocusInspector {
 public:
  // Both run on the inspector's thread: on_verdict after each inspection,
  // on_edit when a watch ends.
  FocusInspector(std::function<void()> on_verdict,
                 std::function<void(EditEntry)> on_edit);
  ~FocusInspector();

  FocusInspector(const FocusInspector&) = delete;
  FocusInspector& operator=(const FocusInspector&) = delete;
  FocusInspector(FocusInspector&&) = delete;
  FocusInspector& operator=(FocusInspector&&) = delete;

  // Starts inspecting what has keyboard focus now.
  void Inspect();
  // The verdict on the latest Inspect(), or nothing while it is running.
  [[nodiscard]] std::optional<FocusVerdict> Verdict();
  // Watches the focused text box, which pasted_text was just pasted into,
  // until the user is done with it, then reports what the dictation became
  // through on_edit, under history_id. The next Inspect() or Watch() ends
  // the watch.
  void Watch(std::string history_id, std::string pasted_text);

 private:
  void Run();

  const std::function<void()> on_verdict_;
  const std::function<void(EditEntry)> on_edit_;
  std::mutex mutex_;
  std::condition_variable wake_;
  uint64_t requested_ = 0;
  uint64_t completed_ = 0;
  bool stopping_ = false;
  FocusVerdict verdict_;
  // History id and pasted text of a watch to start.
  std::optional<std::pair<std::string, std::string>> watch_request_;

  // Declared last: members are destroyed in reverse order, and the thread
  // uses every member above until the destructor has joined it.
  std::thread thread_;
};

}  // namespace sotto
