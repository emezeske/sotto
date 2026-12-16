#include "controller.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <utility>

#include "foreground_app.h"
#include "keyboard_hook.h"
#include "log.h"
#include "reply.h"

namespace sotto {

namespace {

// Longer than this after the last reply, a reply starts a new message.
constexpr auto kReplyRunLimit = std::chrono::minutes{30};

double MillisecondsBetween(std::chrono::steady_clock::time_point from,
                           std::chrono::steady_clock::time_point to) {
  return std::chrono::duration<double, std::milli>(to - from).count();
}

// How often a held-back paste checks again.
constexpr auto kPasteWaitIntervalMilliseconds = UINT{15};
// Long enough for nearly every focus check, short enough not to be felt.
constexpr auto kFocusWait = std::chrono::milliseconds{200};
// A modifier held longer than this is held on purpose (the user is typing
// on), and the paste goes ahead with it.
constexpr auto kModifierWait = std::chrono::milliseconds{1500};

// Shift, Alt or Win held would turn Ctrl+V into another shortcut
// (Ctrl+Shift+V is Markdown preview in VS Code) and Enter into Shift+Enter.
bool PasteChangingModifierHeld() {
  return std::ranges::any_of(
      std::array{VK_SHIFT, VK_MENU, VK_LWIN, VK_RWIN}, [](int key) {
        return (static_cast<uint16_t>(GetAsyncKeyState(key)) & 0x8000U) != 0;
      });
}

}  // namespace

Controller::Controller(const Config& config, ControllerParts parts)
    : config_(config), parts_(parts) {}

void Controller::Fail() {
  KillTimer(parts_.window, kPasteWaitTimerId);
  waiting_result_.reset();
  state_ = State::kFailed;
  parts_.tray.SetState(TrayIcon::State::kFailed);
  if (stop_when_idle_) {
    PostMessageW(parts_.window, WM_CLOSE, 0, 0);
  }
}

void Controller::OnTranscriberReady(bool loaded) {
  // A failure reported earlier (the keyboard hook) stays shown.
  if (!loaded || state_ == State::kFailed) {
    Fail();
    return;
  }
  if (config_.keep_microphone_open) {
    parts_.capture.Start();
  }
  EnterIdle();
  Log("Ready");
}

void Controller::OnHotkeyDown(Hotkey hotkey) {
  if (paused_) {
    return;
  }
  if (state_ == State::kRecording && hands_free_ != HandsFree::kOff) {
    if (IsDoubleTap(config_, hands_free_, hotkey == active_hotkey_,
                    Clock::now() - pressed_at_)) {
      ListenUntilTold();
      return;
    }
    Finish("a tap");
    return;
  }
  // Closing once the dictation under way is pasted; nothing new starts.
  if (stop_when_idle_) {
    return;
  }
  if (state_ == State::kFinalizing) {
    // Started once the previous dictation is pasted; the pre-roll still
    // holds the first words, unless finalizing outlasts it.
    pressed_while_finalizing_ = true;
    pressed_while_finalizing_at_ = Clock::now();
    pressed_while_finalizing_hotkey_ = hotkey;
    return;
  }
  if (state_ != State::kIdle) {
    return;
  }
  StartRecording(Clock::now(), hotkey);
}

void Controller::StartRecording(Clock::time_point pressed_at, Hotkey hotkey) {
  // Also retries a microphone that failed or went away since the last time.
  if (!parts_.capture.IsRunning()) {
    parts_.capture.Start();
  }
  pressed_at_ = pressed_at;
  app_ = ForegroundAppName();
  parts_.transcriber.Begin(++utterance_id_);
  state_ = State::kRecording;
  parts_.tray.SetState(TrayIcon::State::kRecording);
  parts_.unpasted.Hide();
  active_hotkey_ = hotkey;
  const auto replying = hotkey == Hotkey::kReply;
  parts_.overlay.ShowListening(replying);
  // Finds the caret, so the overlay can sit just above it, and the text to
  // reply to.
  awaiting_placement_ = true;
  parts_.focus.Inspect({.capture_selection = replying});
}

void Controller::OnFocusVerdict() {
  if (waiting_result_.has_value()) {
    PasteWhenReady();
    return;
  }
  if (!awaiting_placement_ || state_ != State::kRecording) {
    return;
  }
  // Nothing yet: this was the previous dictation's verdict, posted just
  // before this key-down asked again. The overlay waits for its own.
  const auto verdict = parts_.focus.Verdict();
  if (!verdict.has_value()) {
    return;
  }
  awaiting_placement_ = false;
  parts_.overlay.PlaceNear(verdict->anchor);
}

void Controller::OnHotkeyUp(Hotkey hotkey) {
  pressed_while_finalizing_ = false;
  if (state_ != State::kRecording || hotkey != active_hotkey_) {
    return;
  }
  // The key-up of the tap that started a hands-free dictation, or of the
  // second tap of a double tap.
  if (hands_free_ != HandsFree::kOff) {
    return;
  }
  if (MillisecondsBetween(pressed_at_, Clock::now()) <
      config_.minimum_hold_milliseconds) {
    StartHandsFree();
    return;
  }
  Finish("release");
}

void Controller::StartHandsFree() {
  hands_free_ = HandsFree::kUntilPause;
  // Other keys now end the dictation, so the hook reports them all.
  WatchAllKeys(true);
  Log("Hands-free dictation");
}

void Controller::ListenUntilTold() {
  hands_free_ = HandsFree::kUntilTold;
  parts_.overlay.ListenUntilTold();
  Log("Double tap: listening until a tap or a key");
}

void Controller::Finish(const char* reason) {
  if (hands_free_ != HandsFree::kOff) {
    Log("Hands-free dictation ended by {}", reason);
  }
  released_at_ = Clock::now();
  hands_free_ = HandsFree::kOff;
  WatchAllKeys(false);
  parts_.transcriber.End();
  // Runs alongside the last decode, so it costs no latency. Focus is checked
  // again because the user may have clicked elsewhere while speaking.
  awaiting_placement_ = false;
  parts_.focus.Inspect(
      {.return_to_text_box = active_hotkey_ == Hotkey::kReply});
  if (!config_.keep_microphone_open) {
    parts_.capture.Stop();
  }
  state_ = State::kFinalizing;
  parts_.tray.SetState(TrayIcon::State::kTranscribing);
}

void Controller::OnOtherKey(UINT virtual_key) {
  pressed_while_finalizing_ = false;
  if (state_ != State::kRecording) {
    return;
  }
  if (hands_free_ == HandsFree::kOff) {
    Cancel("another key was pressed with the hotkey");
    return;
  }
  if (virtual_key == VK_ESCAPE) {
    Cancel("Esc during a hands-free dictation");
    return;
  }
  // Enter sends: the dictation is pasted, then Enter is pressed. The hook
  // kept the user's own Enter from the app, so nothing is sent early.
  if (virtual_key == VK_RETURN) {
    press_enter_ = true;
    Finish("Enter");
    return;
  }
  // Back at the keyboard: what was said so far is pasted, after the key that
  // was typed.
  Finish("another key");
}

void Controller::OnSilence(uint64_t utterance_id, bool heard_speech) {
  if (state_ != State::kRecording || utterance_id != utterance_id_) {
    return;
  }
  switch (EndingAtSilence(hands_free_, heard_speech)) {
    case Ending::kNone:
      return;
    case Ending::kFinish:
      Finish("a pause");
      return;
    case Ending::kCancel:
      Cancel("no speech after the tap");
      return;
  }
}

void Controller::SetPaused(bool paused) {
  if (paused == paused_) {
    return;
  }
  paused_ = paused;
  Log("Dictation {}", paused ? "paused" : "resumed");
  if (paused) {
    pressed_while_finalizing_ = false;
    if (state_ == State::kRecording) {
      Cancel("paused");
    } else if (state_ == State::kIdle) {
      EnterIdle();
    }
    return;
  }
  if (state_ == State::kPaused) {
    if (config_.keep_microphone_open) {
      parts_.capture.Start();
    }
    EnterIdle();
  }
}

void Controller::CheckRecording() {
  if (state_ != State::kRecording) {
    return;
  }
  if (hands_free_ != HandsFree::kOff) {
    switch (EndingAtTime(config_, hands_free_, Clock::now() - pressed_at_)) {
      case Ending::kNone:
        return;
      case Ending::kFinish:
        Finish(std::format("its {} minute limit",
                           config_.hands_free_maximum_minutes)
                   .c_str());
        return;
      case Ending::kCancel:
        Cancel(std::format("a double-tap dictation reached its {} minute "
                           "limit",
                           config_.until_told_maximum_minutes)
                   .c_str());
        return;
    }
    return;
  }
  const auto virtual_key = active_hotkey_ == Hotkey::kReply
                               ? config_.reply_hotkey_virtual_key
                               : config_.hotkey_virtual_key;
  const auto key_state = GetAsyncKeyState(static_cast<int>(virtual_key));
  if ((static_cast<uint16_t>(key_state) & 0x8000U) != 0) {
    return;
  }
  Log("The hotkey is up but its key-up never arrived; ending the dictation");
  ForgetHotkeyHeld();
  OnHotkeyUp(active_hotkey_);
}

void Controller::OnPartialText(uint64_t utterance_id,
                               const std::string& final_text,
                               const std::string& provisional_text) {
  if (utterance_id != utterance_id_ ||
      (state_ != State::kRecording && state_ != State::kFinalizing)) {
    return;
  }
  parts_.overlay.SetText(final_text, provisional_text);
}

void Controller::OnTranscript(uint64_t utterance_id, UtteranceResult result) {
  // A result for a cancelled utterance can still arrive; only the current
  // one counts.
  if (state_ != State::kFinalizing || utterance_id != utterance_id_) {
    return;
  }
  parts_.overlay.Hide();
  waiting_result_ = std::move(result);
  waiting_since_ = Clock::now();
  PasteWhenReady();
}

void Controller::OnPasteWaitTimer() { PasteWhenReady(); }

void Controller::PasteWhenReady() {
  if (!waiting_result_.has_value()) {
    KillTimer(parts_.window, kPasteWaitTimerId);
    return;
  }
  const auto waited = Clock::now() - waiting_since_;
  const auto focus_pending =
      !parts_.focus.Verdict().has_value() && waited < kFocusWait;
  const auto modifier_held =
      PasteChangingModifierHeld() && waited < kModifierWait;
  if (focus_pending || modifier_held) {
    SetTimer(parts_.window, kPasteWaitTimerId, kPasteWaitIntervalMilliseconds,
             nullptr);
    return;
  }
  KillTimer(parts_.window, kPasteWaitTimerId);
  if (waited > std::chrono::milliseconds{kPasteWaitIntervalMilliseconds}) {
    Log("Held the paste {:.0f} ms",
        std::chrono::duration<double, std::milli>(waited).count());
  }
  const auto result = std::move(*waiting_result_);
  waiting_result_.reset();
  Paste(result);
}

void Controller::Paste(const UtteranceResult& result) {
  const auto press_enter = std::exchange(press_enter_, false);
  if (result.text.empty()) {
    Log("Heard nothing in {:.1f} s of audio",
        static_cast<double>(result.audio.size()) / kSampleRate);
    // The user's Enter was held back; with nothing to paste it still counts.
    if (press_enter) {
      static_cast<void>(parts_.inserter.PressEnter());
    }
    EnterIdle();
    return;
  }

  // A check still unfinished after kFocusWait counts as a text input:
  // pasting into the wrong place is harmless, and waiting longer would be
  // felt.
  const auto focus = parts_.focus.Verdict().value_or(
      FocusVerdict{FocusKind::kUnknown, "still inspecting"});
  auto text = result.text;
  if (active_hotkey_ == Hotkey::kReply) {
    const auto selection = parts_.focus.TakeSelection();
    Log("Reply: {}",
        selection.empty()
            ? std::string{"nothing selected, or the app does not "
                          "show its selection to UI Automation"}
            : std::format("quoting {} characters", selection.size()));
    const auto follows_reply = reply_window_ == GetForegroundWindow() &&
                               Clock::now() - replied_at_ < kReplyRunLimit;
    text = QuotedReply(selection, result.text, follows_reply);
  }
  auto pasted = false;
  if (focus.kind != FocusKind::kNotTextInput) {
    // No trailing space for a message about to be sent.
    const auto separate = config_.append_trailing_space && !press_enter;
    pasted = parts_.inserter.Insert(separate ? text + ' ' : text, press_enter);
  }
  if (!pasted) {
    parts_.unpasted.Show(text);
  }
  if (pasted && active_hotkey_ == Hotkey::kReply && !press_enter) {
    reply_window_ = GetForegroundWindow();
    replied_at_ = Clock::now();
  } else if (press_enter) {
    reply_window_ = nullptr;
  }
  const auto hold_milliseconds = MillisecondsBetween(pressed_at_, released_at_);
  const auto release_to_insert_milliseconds =
      MillisecondsBetween(released_at_, Clock::now());
  // Characters, not UTF-8 bytes: continuation bytes are not counted.
  const auto characters = std::ranges::count_if(result.text, [](char c) {
    return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U;
  });
  auto outcome = "Could not paste";
  if (pasted) {
    outcome = press_enter ? "Pasted and sent" : "Pasted";
  }
  Log("{} {} chars into {} ({}): held {:.0f} ms, {} segments, final decode "
      "{:.0f} ms, release to insert {:.0f} ms",
      outcome, characters, app_, focus.description, hold_milliseconds,
      result.segment_count, result.finish_milliseconds,
      release_to_insert_milliseconds);

  const auto history_id = parts_.history.Record(
      {.app = app_,
       .text = result.text,
       .raw_text = result.raw_text,
       .audio = &result.audio,
       .pasted = pasted,
       .pressed_enter = pasted && press_enter,
       .segment_count = result.segment_count,
       .hold_milliseconds = hold_milliseconds,
       .finish_milliseconds = result.finish_milliseconds,
       .release_to_insert_milliseconds = release_to_insert_milliseconds});
  // What the user then changes in the text box is what Sotto got wrong. A
  // sent message cannot be changed.
  if (pasted && !press_enter) {
    parts_.focus.Watch(history_id, result.text);
  }
  EnterIdle();
}

void Controller::Cancel(const char* reason) {
  hands_free_ = HandsFree::kOff;
  press_enter_ = false;
  WatchAllKeys(false);
  parts_.transcriber.Cancel();
  if (!config_.keep_microphone_open) {
    parts_.capture.Stop();
  }
  awaiting_placement_ = false;
  parts_.overlay.Hide();
  Log("Cancelled: {}", reason);
  EnterIdle();
}

bool Controller::StopWhenIdle() {
  if (state_ != State::kRecording && state_ != State::kFinalizing) {
    return false;
  }
  if (!stop_when_idle_) {
    // scripts/run.py looks for this line to know it should keep waiting.
    Log("Asked to stop during a dictation; stopping once it is pasted");
  }
  stop_when_idle_ = true;
  return true;
}

void Controller::EnterIdle() {
  if (stop_when_idle_) {
    state_ = State::kIdle;
    pressed_while_finalizing_ = false;
    // After the clipboard is put back (300 ms after a paste) and the app has
    // long since read the paste.
    constexpr auto kStopDelayMilliseconds = UINT{500};
    SetTimer(parts_.window, kStopTimerId, kStopDelayMilliseconds, nullptr);
    return;
  }
  if (paused_) {
    state_ = State::kPaused;
    parts_.tray.SetState(TrayIcon::State::kPaused);
    // Lets other apps have the microphone, and turns off Windows' indicator.
    parts_.capture.Stop();
    return;
  }
  state_ = State::kIdle;
  parts_.tray.SetState(TrayIcon::State::kIdle);
  if (pressed_while_finalizing_) {
    pressed_while_finalizing_ = false;
    // From the real press, so a hold that began while finalizing is not
    // taken for a tap.
    StartRecording(pressed_while_finalizing_at_,
                   pressed_while_finalizing_hotkey_);
  }
}

}  // namespace sotto
