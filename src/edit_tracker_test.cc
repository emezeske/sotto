#include "edit_tracker.h"

#include <gtest/gtest.h>

#include <optional>
#include <string>

namespace sotto {
namespace {

TEST(EditTrackerTest, FindsAnEditInsideTheDictation) {
  auto tracker = EditTracker{};
  ASSERT_TRUE(tracker.Start(L"Dear Sam, the meating is at noon. Thanks",
                            L"the meating is at noon."));
  EXPECT_EQ(tracker.Find(L"Dear Sam, the meeting is at 1 pm. Thanks"),
            std::optional<std::wstring>{L"the meeting is at 1 pm."});
}

TEST(EditTrackerTest, UnchangedDictationReadsTheSame) {
  auto tracker = EditTracker{};
  ASSERT_TRUE(tracker.Start(L"before dictated text after", L"dictated text"));
  EXPECT_EQ(tracker.Find(L"before dictated text after"),
            std::optional<std::wstring>{L"dictated text"});
}

TEST(EditTrackerTest, EditsFarFromTheDictationDoNotMatter) {
  auto tracker = EditTracker{};
  const auto start =
      std::wstring(100, L'x') + L" context. Dictated words." + L" tail";
  ASSERT_TRUE(tracker.Start(start, L"Dictated words."));
  const auto later = L"NEW " + std::wstring(100, L'x') +
                     L" context. Dictated word." + L" tail";
  EXPECT_EQ(tracker.Find(later),
            std::optional<std::wstring>{L"Dictated word."});
}

TEST(EditTrackerTest, DictationAloneInTheBox) {
  auto tracker = EditTracker{};
  ASSERT_TRUE(tracker.Start(L"Only this. ", L"Only this."));
  EXPECT_EQ(tracker.Find(L"Only this, fixed. "),
            std::optional<std::wstring>{L"Only this, fixed."});
}

TEST(EditTrackerTest, AppendedTextAfterADictationAtTheEnd) {
  auto tracker = EditTracker{};
  // Nothing follows the dictation, so everything after the leading anchor
  // counts as the dictation, including what the user typed after it.
  ASSERT_TRUE(tracker.Start(L"Prefix: dictated", L"dictated"));
  EXPECT_EQ(tracker.Find(L"Prefix: dictated and typed"),
            std::optional<std::wstring>{L"dictated and typed"});
}

TEST(EditTrackerTest, ClearedBoxLosesTheAnchors) {
  auto tracker = EditTracker{};
  ASSERT_TRUE(tracker.Start(L"Hello there. Dictated. Bye", L"Dictated."));
  EXPECT_FALSE(tracker.Find(L"").has_value());
  EXPECT_FALSE(tracker.Find(L"Something else entirely").has_value());
}

// With no text around the dictation there are no anchors to lose, so a box
// emptied by sending its message must still count as cleared.
TEST(EditTrackerTest, ClearedBoxThatHeldOnlyTheDictation) {
  auto tracker = EditTracker{};
  ASSERT_TRUE(tracker.Start(L"Only this. ", L"Only this."));
  EXPECT_FALSE(tracker.Find(L"").has_value());
  EXPECT_FALSE(tracker.Find(L"\r\n").has_value());
}

// A chat box reports its empty-state hint as its text. When the dictation was
// all the box held there are no anchors, so that hint must not pass for an
// edit: it shares no word with what was dictated.
TEST(EditTrackerTest, PlaceholderOfAnEmptiedBoxIsNoEdit) {
  auto tracker = EditTracker{};
  ASSERT_TRUE(
      tracker.Start(L"Please rebase onto main. ", L"Please rebase onto main."));
  EXPECT_FALSE(tracker.Find(L"Queue another message\u2026").has_value());
  EXPECT_EQ(tracker.Find(L"Please rebase onto main first."),
            std::optional<std::wstring>{L"Please rebase onto main first."});
}

TEST(EditTrackerTest, ShortAnchorsMustStayAtTheEnds) {
  auto tracker = EditTracker{};
  // "Hi " starts the box; its other occurrence, later on, is not the anchor.
  ASSERT_TRUE(tracker.Start(L"Hi dictated. Bye", L"dictated."));
  EXPECT_FALSE(tracker.Find(L"Oh. Hi dictated. Bye").has_value());
  EXPECT_EQ(tracker.Find(L"Hi dictated, edited. Bye"),
            std::optional<std::wstring>{L"dictated, edited."});
}

TEST(EditTrackerTest, MissingPasteCannotBeTracked) {
  auto tracker = EditTracker{};
  EXPECT_FALSE(tracker.Start(L"some other text", L"dictated"));
  EXPECT_FALSE(tracker.Start(L"some other text", L""));
}

TEST(ClassifyEditTest, TrailingSpaceAloneIsUnchanged) {
  EXPECT_EQ(ClassifyEdit(L"See you soon. ", L"See you soon."),
            EditKind::kUnchanged);
}

TEST(ClassifyEditTest, PunctuationAndCaseAreRestyling) {
  EXPECT_EQ(ClassifyEdit(L"see you soon.", L"See you soon!"),
            EditKind::kRestyled);
}

TEST(ClassifyEditTest, ContinuingAfterTheLastWordIsAdding) {
  EXPECT_EQ(
      ClassifyEdit(L"The build failed. ", L"The build failed, what a pain!"),
      EditKind::kAdded);
}

TEST(ClassifyEditTest, TypingStraightOntoTheFinalPeriodIsAdding) {
  EXPECT_EQ(ClassifyEdit(L"Run the tests. ", L"Run the tests.woul"),
            EditKind::kAdded);
}

TEST(ClassifyEditTest, TypingBeforeAndAmongTheWordsIsAdding) {
  EXPECT_EQ(ClassifyEdit(L"open the settings file",
                         L"please open the UserPresets settings file"),
            EditKind::kAdded);
}

TEST(ClassifyEditTest, ReplacingAMisheardWordIsACorrection) {
  EXPECT_EQ(ClassifyEdit(L"the meating is at noon", L"the meeting is at noon"),
            EditKind::kCorrected);
}

TEST(ClassifyEditTest, DeletingAWordIsACorrection) {
  EXPECT_EQ(ClassifyEdit(L"I think um we should go", L"I think we should go"),
            EditKind::kCorrected);
}

TEST(ClassifyEditTest, KeepingFewerThanHalfTheWordsIsARewrite) {
  EXPECT_EQ(ClassifyEdit(L"let us meet on Tuesday at noon",
                         L"Queue another message..."),
            EditKind::kRewritten);
}

}  // namespace
}  // namespace sotto
