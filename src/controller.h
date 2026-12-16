#pragma once

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>

#include "audio_capture.h"
#include "config.h"
#include "focus_inspector.h"
#include "hands_free.h"
#include "history.h"
#include "keyboard_hook.h"
#include "live_overlay.h"
#include "text_inserter.h"
#include "transcriber.h"
#include "tray_icon.h"
#include "unpasted_text_window.h"

namespace sotto {

// What the controller drives; each outlives it.
struct ControllerParts {
  // Receives kPasteWaitTimerId's WM_TIMER.
  HWND window;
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
//
// Holding the hotkey dictates until it is released. A tap (released within
// the minimum hold, with no other key) starts a hands-free dictation instead,
// which ends at a pause in speech, at another tap, or at another key: Esc
// cancels, Enter pastes and then presses Enter, anything else pastes what was
// said so far. A double tap makes it listen through any pause, until a tap or
// a key ends it, and cancels it at a long time limit. The reply hotkey does
// the same, and pastes the text that was selected when it went down as a
// quote above the dictation.
class Controller {
 public:
  static constexpr UINT_PTR kPasteWaitTimerId = 3;
  // Closes the window, a moment after a deferred stop's paste.
  static constexpr UINT_PTR kStopTimerId = 4;

  Controller(const Config& config, ControllerParts parts);
  ~Controller() = default;

  Controller(const Controller&) = delete;
  Controller& operator=(const Controller&) = delete;
  Controller(Controller&&) = delete;
  Controller& operator=(Controller&&) = delete;

  // Something Sotto cannot work without failed; the reason is logged.
  void Fail();
  void OnTranscriberReady(bool loaded);
  void OnHotkeyDown(Hotkey hotkey);
  void OnHotkeyUp(Hotkey hotkey);
  // Another key went down: while the hotkey is held, or during a hands-free
  // dictation.
  void OnOtherKey(UINT virtual_key);
  // Called a few times a second while running. Ends a hold-to-dictate
  // recording whose hotkey is no longer down though its key-up never
  // arrived, which would otherwise record until the next press, and a
  // hands-free one that reached its time limit.
  void CheckRecording();
  void OnPartialText(uint64_t utterance_id,
                     const std::string& final_text,
                     const std::string& provisional_text);
  // The transcriber heard the speaker stop, or heard no speech at all.
  void OnSilence(uint64_t utterance_id, bool heard_speech);
  // The focus inspector finished; its verdict is ready to read.
  void OnFocusVerdict();
  void OnTranscript(uint64_t utterance_id, UtteranceResult result);
  // Called on the window's WM_TIMER for kPasteWaitTimerId.
  void OnPasteWaitTimer();

  // Asked to close (scripts/run.py, rebuilding): false if nothing is under
  // way. During a dictation, true, and the window gets WM_CLOSE again once
  // it is pasted, so a restart never loses what is being said; new
  // dictations are not started meanwhile.
  bool StopWhenIdle();

  // Paused, the microphone is released and the hotkey ignored. A dictation
  // being transcribed still finishes.
  void SetPaused(bool paused);
  [[nodiscard]] bool Paused() const { return paused_; }

 private:
  enum class State {
    kLoading,
    kIdle,
    kRecording,
    kFinalizing,
    kFailed,
    kPaused
  };
  using Clock = std::chrono::steady_clock;

  void StartRecording(Clock::time_point pressed_at, Hotkey hotkey);
  void StartHandsFree();
  void ListenUntilTold();
  // Ends the recording and has the text pasted. reason is what ended it,
  // logged for a hands-free dictation.
  void Finish(const char* reason);
  void Cancel(const char* reason);
  void EnterIdle();
  // Pastes the waiting result once that is safe, or once waiting longer
  // would cost more than it saves.
  void PasteWhenReady();
  void Paste(const UtteranceResult& result);

  const Config& config_;
  ControllerParts parts_;

  State state_ = State::kLoading;
  bool paused_ = false;
  HandsFree hands_free_ = HandsFree::kOff;
  // The hands-free dictation being finished was ended with Enter, which is
  // pressed after the paste.
  bool press_enter_ = false;
  // Between key-down and the first focus verdict, which places the overlay.
  bool awaiting_placement_ = false;
  // The hotkey went down while the previous dictation was finalizing and is
  // still held.
  bool pressed_while_finalizing_ = false;
  Clock::time_point pressed_while_finalizing_at_;
  Hotkey pressed_while_finalizing_hotkey_ = Hotkey::kDictate;
  // The hotkey that started the current dictation; the other one's key-up
  // does not end it.
  Hotkey active_hotkey_ = Hotkey::kDictate;
  bool stop_when_idle_ = false;
  // Where the last reply was pasted, and when: another reply there soon
  // after starts a new paragraph. Forgotten when a message is sent.
  HWND reply_window_ = nullptr;
  Clock::time_point replied_at_;
  uint64_t utterance_id_ = 0;
  std::string app_;
  Clock::time_point pressed_at_;
  Clock::time_point released_at_;
  // A transcript held back until the focus check finishes and the user lets
  // go of Shift, Alt and Win.
  std::optional<UtteranceResult> waiting_result_;
  Clock::time_point waiting_since_;
};

}  // namespace sotto
