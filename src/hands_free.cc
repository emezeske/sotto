#include "hands_free.h"

namespace sotto {

bool IsDoubleTap(const Config& config,
                 HandsFree mode,
                 bool same_hotkey,
                 std::chrono::steady_clock::duration since_first_press) {
  return mode == HandsFree::kUntilPause && same_hotkey &&
         since_first_press <
             std::chrono::milliseconds{config.double_tap_milliseconds};
}

Ending EndingAtSilence(HandsFree mode, bool heard_speech) {
  if (mode != HandsFree::kUntilPause) {
    return Ending::kNone;
  }
  return heard_speech ? Ending::kFinish : Ending::kCancel;
}

Ending EndingAtTime(const Config& config,
                    HandsFree mode,
                    std::chrono::steady_clock::duration elapsed) {
  switch (mode) {
    case HandsFree::kOff:
      return Ending::kNone;
    case HandsFree::kUntilPause:
      return elapsed >= std::chrono::minutes{config.hands_free_maximum_minutes}
                 ? Ending::kFinish
                 : Ending::kNone;
    case HandsFree::kUntilTold:
      return elapsed >= std::chrono::minutes{config.until_told_maximum_minutes}
                 ? Ending::kCancel
                 : Ending::kNone;
  }
  return Ending::kNone;
}

}  // namespace sotto
