#pragma once

#include <windows.h>

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>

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
// takes text and where its caret is. UI Automation calls into the focused
// app's process and can stall on a hung app, so it stays off the UI thread
// and runs with timeouts.
class FocusInspector {
 public:
  // on_verdict runs on the inspector's thread after each inspection.
  explicit FocusInspector(std::function<void()> on_verdict);
  ~FocusInspector();

  FocusInspector(const FocusInspector&) = delete;
  FocusInspector& operator=(const FocusInspector&) = delete;
  FocusInspector(FocusInspector&&) = delete;
  FocusInspector& operator=(FocusInspector&&) = delete;

  // Starts inspecting what has keyboard focus now.
  void Inspect();
  // The verdict on the latest Inspect(), or nothing while it is running.
  [[nodiscard]] std::optional<FocusVerdict> Verdict();

 private:
  void Run();

  const std::function<void()> on_verdict_;
  std::mutex mutex_;
  std::condition_variable wake_;
  uint64_t requested_ = 0;
  uint64_t completed_ = 0;
  bool stopping_ = false;
  FocusVerdict verdict_;

  // Declared last: members are destroyed in reverse order, and the thread
  // uses every member above until the destructor has joined it.
  std::thread thread_;
};

}  // namespace sotto
