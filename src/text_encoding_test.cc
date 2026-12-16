#include "text_encoding.h"

#include <gtest/gtest.h>

namespace sotto {
namespace {

TEST(TextEncodingTest, RoundTripsNonAscii) {
  const auto utf8 =
      std::string{"Mezeske caf\xC3\xA9 \xE6\x97\xA5\xF0\x9F\x8E\xB5"};
  const auto wide = Widen(utf8);
  EXPECT_EQ(wide, L"Mezeske café 日\U0001F3B5");
  EXPECT_EQ(Narrow(wide), utf8);
}

TEST(TextEncodingTest, InvalidUtf8BecomesEmpty) {
  EXPECT_EQ(Widen("bad \xC3"), L"");
  EXPECT_EQ(Widen(""), L"");
  EXPECT_EQ(Narrow(L""), "");
}

}  // namespace
}  // namespace sotto
