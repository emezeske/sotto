#pragma once

#include <chrono>
#include <cstdint>
#include <string>

#include "audio_capture.h"
#include "config.h"
#include "focus_inspector.h"
#include "history.h"
#include "live_overlay.h"
#include "text_inserter.h"
#include "transcriber.h"
#include "tray_icon.h"
#include "unpasted_text_window.h"

namespace sotto {

// What the controller drives; each outlives it.
struct ControllerParts {
  AudioCapture& capture;
  Transcriber& transcriber;
  TextInserter& inserter;
  TrayIcon& tray;
  History& history;
  LiveOverlay& overlay;
  UnpastedTextWindow& unpasted;
  FocusInspector& focus;
};

// The dictation state machine. UI thread only.
class Controller {
 public:
  Controller(const Config& config, ControllerParts parts);
  ~Controller() = default;

  Controller(const Controller&) = delete;
  Controller& operator=(const Controller&) = delete;
  Controller(Controller&&) = delete;
  Controller& operator=(Controller&&) = delete;

  // Something Sotto cannot work without failed; the reason is logged.
  void Fail();
  void OnTranscriberReady(bool loaded);
  void OnHotkeyDown();
  void OnHotkeyUp();
  void OnOtherKeyWhileHotkeyHeld();
  // Called a few times a second. While recording, ends the dictation if the
  // hotkey is no longer down though its key-up never arrived, which would
  // otherwise leave Sotto recording until the next press.
  void CheckHotkeyStillHeld();
  void OnPartialText(uint64_t utterance_id,
                     const std::string& final_text,
                     const std::string& provisional_text);
  // The focus inspector finished; its verdict is ready to read.
  void OnFocusVerdict();
  void OnTranscript(uint64_t utterance_id, const UtteranceResult& result);

 private:
  enum class State { kLoading, kIdle, kRecording, kFinalizing, kFailed };
  using Clock = std::chrono::steady_clock;

  void Cancel(const char* reason);
  void EnterIdle();

  const Config& config_;
  ControllerParts parts_;

  State state_ = State::kLoading;
  // Between key-down and the first focus verdict, which places the overlay.
  bool awaiting_placement_ = false;
  // The hotkey went down while the previous dictation was finalizing and is
  // still held.
  bool pressed_while_finalizing_ = false;
  uint64_t utterance_id_ = 0;
  std::string app_;
  Clock::time_point pressed_at_;
  Clock::time_point released_at_;
};

}  // namespace sotto
