#include "tray_icon.h"

#include <gtest/gtest.h>

#include <string>

namespace sotto {
namespace {

TEST(TrayIconTest, RecentMenuLabelIsOneLine) {
  EXPECT_EQ(RecentMenuLabel("  first line\n\nsecond\tline  "),
            L"first line second line");
}

TEST(TrayIconTest, RecentMenuLabelDoublesAmpersands) {
  EXPECT_EQ(RecentMenuLabel("salt & pepper"), L"salt && pepper");
}

TEST(TrayIconTest, RecentMenuLabelCutsLongTextShort) {
  const auto label = RecentMenuLabel(std::string(100, 'a'));
  EXPECT_EQ(label, std::wstring(60, L'a') + L"...");
  EXPECT_EQ(RecentMenuLabel(std::string(60, 'b')), std::wstring(60, L'b'));
}

}  // namespace
}  // namespace sotto
