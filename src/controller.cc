#include "controller.h"

#include <algorithm>
#include <cstdint>

#include "foreground_app.h"
#include "keyboard_hook.h"
#include "log.h"

namespace sotto {

namespace {

double MillisecondsBetween(std::chrono::steady_clock::time_point from,
                           std::chrono::steady_clock::time_point to) {
  return std::chrono::duration<double, std::milli>(to - from).count();
}

}  // namespace

Controller::Controller(const Config& config, ControllerParts parts)
    : config_(config), parts_(parts) {}

void Controller::Fail() {
  state_ = State::kFailed;
  parts_.tray.SetState(TrayIcon::State::kFailed);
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

void Controller::OnHotkeyDown() {
  if (state_ == State::kFinalizing) {
    // Started once the previous dictation is pasted; the pre-roll still
    // holds the first words, unless finalizing outlasts it.
    pressed_while_finalizing_ = true;
    return;
  }
  if (state_ != State::kIdle) {
    return;
  }
  // Also retries a microphone that failed or went away since the last time.
  if (!parts_.capture.IsRunning()) {
    parts_.capture.Start();
  }
  pressed_at_ = Clock::now();
  app_ = ForegroundAppName();
  parts_.transcriber.Begin(++utterance_id_);
  state_ = State::kRecording;
  parts_.tray.SetState(TrayIcon::State::kRecording);
  parts_.unpasted.Hide();
  parts_.overlay.ShowListening();
  // Finds the caret, so the overlay can sit just above it.
  awaiting_placement_ = true;
  parts_.focus.Inspect();
}

void Controller::OnFocusVerdict() {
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

void Controller::OnHotkeyUp() {
  pressed_while_finalizing_ = false;
  if (state_ != State::kRecording) {
    return;
  }
  released_at_ = Clock::now();
  if (MillisecondsBetween(pressed_at_, released_at_) <
      config_.minimum_hold_milliseconds) {
    Cancel("tap shorter than the minimum hold");
    return;
  }
  parts_.transcriber.End();
  // Runs alongside the last decode, so it costs no latency. Focus is checked
  // again because the user may have clicked elsewhere while speaking.
  awaiting_placement_ = false;
  parts_.focus.Inspect();
  if (!config_.keep_microphone_open) {
    parts_.capture.Stop();
  }
  state_ = State::kFinalizing;
  parts_.tray.SetState(TrayIcon::State::kTranscribing);
}

void Controller::OnOtherKeyWhileHotkeyHeld() {
  pressed_while_finalizing_ = false;
  if (state_ == State::kRecording) {
    Cancel("another key was pressed with the hotkey");
  }
}

void Controller::CheckHotkeyStillHeld() {
  if (state_ != State::kRecording) {
    return;
  }
  const auto key_state =
      GetAsyncKeyState(static_cast<int>(config_.hotkey_virtual_key));
  if ((static_cast<uint16_t>(key_state) & 0x8000U) != 0) {
    return;
  }
  Log("The hotkey is up but its key-up never arrived; ending the dictation");
  ForgetHotkeyHeld();
  OnHotkeyUp();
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

void Controller::OnTranscript(uint64_t utterance_id,
                              const UtteranceResult& result) {
  // A result for a cancelled utterance can still arrive; only the current
  // one counts.
  if (state_ != State::kFinalizing || utterance_id != utterance_id_) {
    return;
  }
  parts_.overlay.Hide();
  if (result.text.empty()) {
    Log("Heard nothing in {:.1f} s of audio",
        static_cast<double>(result.audio.size()) / kSampleRate);
    EnterIdle();
    return;
  }

  // An unfinished check counts as a text input: pasting into the wrong
  // place is harmless, and waiting for the check would cost latency.
  const auto focus = parts_.focus.Verdict().value_or(
      FocusVerdict{FocusKind::kUnknown, "still inspecting"});
  auto pasted = false;
  if (focus.kind != FocusKind::kNotTextInput) {
    pasted = parts_.inserter.Insert(
        config_.append_trailing_space ? result.text + ' ' : result.text);
  }
  if (!pasted) {
    parts_.unpasted.Show(result.text);
  }
  const auto hold_milliseconds = MillisecondsBetween(pressed_at_, released_at_);
  const auto release_to_insert_milliseconds =
      MillisecondsBetween(released_at_, Clock::now());
  // Characters, not UTF-8 bytes: continuation bytes are not counted.
  const auto characters = std::ranges::count_if(result.text, [](char c) {
    return (static_cast<unsigned char>(c) & 0xC0U) != 0x80U;
  });
  Log("{} {} chars into {} ({}): held {:.0f} ms, {} segments, final decode "
      "{:.0f} ms, release to insert {:.0f} ms",
      pasted ? "Pasted" : "Could not paste", characters, app_,
      focus.description, hold_milliseconds, result.segment_count,
      result.finish_milliseconds, release_to_insert_milliseconds);

  parts_.history.Record(
      {.app = app_,
       .text = result.text,
       .raw_text = result.raw_text,
       .audio = &result.audio,
       .pasted = pasted,
       .segment_count = result.segment_count,
       .hold_milliseconds = hold_milliseconds,
       .finish_milliseconds = result.finish_milliseconds,
       .release_to_insert_milliseconds = release_to_insert_milliseconds});
  EnterIdle();
}

void Controller::Cancel(const char* reason) {
  parts_.transcriber.Cancel();
  if (!config_.keep_microphone_open) {
    parts_.capture.Stop();
  }
  awaiting_placement_ = false;
  parts_.overlay.Hide();
  Log("Cancelled: {}", reason);
  EnterIdle();
}

void Controller::EnterIdle() {
  state_ = State::kIdle;
  parts_.tray.SetState(TrayIcon::State::kIdle);
  if (pressed_while_finalizing_) {
    pressed_while_finalizing_ = false;
    OnHotkeyDown();
  }
}

}  // namespace sotto
