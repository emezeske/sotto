#pragma once

#include <chrono>

#include "config.h"

namespace sotto {

// How a dictation ends, which depends on how it was started.
enum class HandsFree {
  // The hotkey is held: it ends at key-up.
  kOff,
  // One tap: it ends at a pause in speech, or at a key.
  kUntilPause,
  // Two taps: only a key ends it, so a long pause to think loses nothing.
  kUntilTold,
};

// What a hands-free dictation should do now.
enum class Ending { kNone, kFinish, kCancel };

// Whether a press of a hotkey, since_first_press after the press that
// started a one-tap dictation, is the second tap of a double tap. Only the
// key that started it counts; the other hotkey ends the dictation as before.
[[nodiscard]] bool IsDoubleTap(
    const Config& config,
    HandsFree mode,
    bool same_hotkey,
    std::chrono::steady_clock::duration since_first_press);

// What the transcriber reporting a pause (or, with heard_speech false, no
// speech at all since the tap) does to a hands-free dictation.
[[nodiscard]] Ending EndingAtSilence(HandsFree mode, bool heard_speech);

// What a hands-free dictation elapsed since its first press does on reaching
// its time limit.
[[nodiscard]] Ending EndingAtTime(const Config& config,
                                  HandsFree mode,
                                  std::chrono::steady_clock::duration elapsed);

}  // namespace sotto
