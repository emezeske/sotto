#include "live_overlay.h"

#include <gtest/gtest.h>

#include <chrono>

namespace sotto {
namespace {

using std::chrono::milliseconds;

constexpr auto kStart = OverlayText::Clock::time_point{std::chrono::hours{1}};

// Shows "hello world" as a rewrite of "hello word" at kStart, so the next
// rewrite waits until kStart + kMinimumRewriteInterval.
OverlayText AfterRewrite() {
  auto text = OverlayText{};
  EXPECT_TRUE(text.Offer(L"", L"hello word", kStart - milliseconds{100}));
  EXPECT_TRUE(text.Offer(L"", L"hello world", kStart));
  return text;
}

TEST(OverlayTextTest, AdditionsShowAtOnce) {
  auto text = AfterRewrite();
  EXPECT_TRUE(text.Offer(L"", L"hello world how", kStart + milliseconds{10}));
  EXPECT_TRUE(
      text.Offer(L"hello world how", L"are", kStart + milliseconds{20}));
  EXPECT_EQ(text.Joined(), L"hello world how are");
  EXPECT_EQ(text.Final(), L"hello world how");
  EXPECT_FALSE(text.WaitingUntil().has_value());
}

TEST(OverlayTextTest, RewriteWaitsAndTheNewestShows) {
  auto text = AfterRewrite();
  EXPECT_FALSE(text.Offer(L"", L"hello there", kStart + milliseconds{100}));
  EXPECT_FALSE(text.Offer(L"", L"yellow world", kStart + milliseconds{200}));
  EXPECT_EQ(text.Joined(), L"hello world");
  EXPECT_EQ(text.WaitingUntil(), kStart + OverlayText::kMinimumRewriteInterval);

  EXPECT_TRUE(text.ShowWaiting(kStart + milliseconds{500}));
  EXPECT_EQ(text.Joined(), L"yellow world");
  EXPECT_FALSE(text.ShowWaiting(kStart + milliseconds{600}));
}

TEST(OverlayTextTest, ShownWaitingRewriteStartsTheNextInterval) {
  auto text = AfterRewrite();
  EXPECT_FALSE(text.Offer(L"", L"hello there", kStart + milliseconds{100}));
  EXPECT_TRUE(text.ShowWaiting(kStart + milliseconds{500}));
  EXPECT_FALSE(text.Offer(L"", L"hello friend", kStart + milliseconds{600}));
  EXPECT_EQ(text.WaitingUntil(), kStart + milliseconds{1000});
}

TEST(OverlayTextTest, RewriteAfterTheIntervalShowsAtOnce) {
  auto text = AfterRewrite();
  EXPECT_TRUE(text.Offer(L"", L"hello there", kStart + milliseconds{500}));
  EXPECT_EQ(text.Joined(), L"hello there");
}

TEST(OverlayTextTest, AdditionDropsTheWaitingRewrite) {
  auto text = AfterRewrite();
  EXPECT_FALSE(text.Offer(L"", L"hello there", kStart + milliseconds{100}));
  EXPECT_TRUE(text.Offer(L"hello world", L"again", kStart + milliseconds{200}));
  EXPECT_FALSE(text.WaitingUntil().has_value());
  EXPECT_FALSE(text.ShowWaiting(kStart + milliseconds{500}));
  EXPECT_EQ(text.Joined(), L"hello world again");
}

TEST(OverlayTextTest, ClearForgetsTheLastRewrite) {
  auto text = AfterRewrite();
  EXPECT_FALSE(text.Offer(L"", L"hello there", kStart + milliseconds{100}));
  text.Clear();
  EXPECT_TRUE(text.Empty());
  EXPECT_FALSE(text.WaitingUntil().has_value());
  EXPECT_TRUE(text.Offer(L"", L"good", kStart + milliseconds{110}));
  EXPECT_TRUE(text.Offer(L"", L"bad", kStart + milliseconds{120}));
  EXPECT_EQ(text.Joined(), L"bad");
}

}  // namespace
}  // namespace sotto
