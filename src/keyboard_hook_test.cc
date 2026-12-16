#include "keyboard_hook.h"

#include <gtest/gtest.h>

namespace sotto {
namespace {

TEST(HookWatchdogTest, LiveHookIsNeverReinstalled) {
  auto watchdog = HookWatchdog{};
  for (auto count = uint64_t{1}; count <= 100; ++count) {
    EXPECT_FALSE(watchdog.HookMissed(count));
  }
}

TEST(HookWatchdogTest, SilentHookIsReinstalledAfterEnoughMisses) {
  auto watchdog = HookWatchdog{};
  EXPECT_FALSE(watchdog.HookMissed(7));
  for (auto miss = 1; miss < HookWatchdog::kMissesBeforeReinstall; ++miss) {
    EXPECT_FALSE(watchdog.HookMissed(7));
  }
  EXPECT_TRUE(watchdog.HookMissed(7));
  // Counting starts again, rather than reinstalling on every key.
  EXPECT_FALSE(watchdog.HookMissed(7));
}

TEST(HookWatchdogTest, AnyHookEventResetsTheCount) {
  auto watchdog = HookWatchdog{};
  EXPECT_FALSE(watchdog.HookMissed(3));
  for (auto miss = 1; miss < HookWatchdog::kMissesBeforeReinstall; ++miss) {
    EXPECT_FALSE(watchdog.HookMissed(3));
  }
  EXPECT_FALSE(watchdog.HookMissed(4));
  for (auto miss = 1; miss < HookWatchdog::kMissesBeforeReinstall; ++miss) {
    EXPECT_FALSE(watchdog.HookMissed(4));
  }
  EXPECT_TRUE(watchdog.HookMissed(4));
}

}  // namespace
}  // namespace sotto
