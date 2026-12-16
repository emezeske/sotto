#include "hands_free.h"

#include <gtest/gtest.h>

#include <chrono>

#include "config.h"

namespace sotto {
namespace {

using std::chrono::milliseconds;
using std::chrono::minutes;

TEST(HandsFreeTest, SecondTapOfTheSameKeySoonAfterIsADoubleTap) {
  const auto config = Config{};
  const auto window = milliseconds{config.double_tap_milliseconds};
  EXPECT_TRUE(IsDoubleTap(config, HandsFree::kUntilPause, true,
                          window - milliseconds{1}));
  EXPECT_FALSE(IsDoubleTap(config, HandsFree::kUntilPause, true, window));
  // The other hotkey, or a third tap, ends the dictation instead.
  EXPECT_FALSE(
      IsDoubleTap(config, HandsFree::kUntilPause, false, milliseconds{100}));
  EXPECT_FALSE(
      IsDoubleTap(config, HandsFree::kUntilTold, true, milliseconds{100}));
  EXPECT_FALSE(IsDoubleTap(config, HandsFree::kOff, true, milliseconds{100}));
}

TEST(HandsFreeTest, OnlyAOneTapDictationEndsAtSilence) {
  EXPECT_EQ(EndingAtSilence(HandsFree::kUntilPause, true), Ending::kFinish);
  EXPECT_EQ(EndingAtSilence(HandsFree::kUntilPause, false), Ending::kCancel);
  EXPECT_EQ(EndingAtSilence(HandsFree::kUntilTold, true), Ending::kNone);
  EXPECT_EQ(EndingAtSilence(HandsFree::kUntilTold, false), Ending::kNone);
  EXPECT_EQ(EndingAtSilence(HandsFree::kOff, true), Ending::kNone);
}

TEST(HandsFreeTest, TimeLimitPastesOneTapAndCancelsDoubleTap) {
  const auto config = Config{};
  const auto one_tap = minutes{config.hands_free_maximum_minutes};
  const auto double_tap = minutes{config.until_told_maximum_minutes};
  ASSERT_LT(one_tap, double_tap);

  EXPECT_EQ(
      EndingAtTime(config, HandsFree::kUntilPause, one_tap - milliseconds{1}),
      Ending::kNone);
  EXPECT_EQ(EndingAtTime(config, HandsFree::kUntilPause, one_tap),
            Ending::kFinish);

  EXPECT_EQ(EndingAtTime(config, HandsFree::kUntilTold, one_tap),
            Ending::kNone);
  EXPECT_EQ(
      EndingAtTime(config, HandsFree::kUntilTold, double_tap - milliseconds{1}),
      Ending::kNone);
  EXPECT_EQ(EndingAtTime(config, HandsFree::kUntilTold, double_tap),
            Ending::kCancel);

  EXPECT_EQ(EndingAtTime(config, HandsFree::kOff, double_tap * 2),
            Ending::kNone);
}

}  // namespace
}  // namespace sotto
