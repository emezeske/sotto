#include "reply.h"

#include <gtest/gtest.h>

namespace sotto {
namespace {

TEST(WithoutControlsTest, DropsButtonLabelsAndObjectCharacters) {
  const auto selection = std::string{
      "Could you try it once more?\n"
      "Copy response to clipboard\n"
      "Bookmark response\n"
      "\xEF\xBF\xBC\n\xEF\xBF\xBC\n"};
  EXPECT_EQ(WithoutControls(
                selection, {"Copy response to clipboard", "Bookmark response"}),
            "Could you try it once more?\n\n");
}

TEST(WithoutControlsTest, DropsALoneListMarker) {
  EXPECT_EQ(
      WithoutControls("It finishes, pastes, and then exits.\n\xE2\x80\xA2\n"
                      "  3.\n",
                      {}),
      "It finishes, pastes, and then exits.\n");
}

TEST(WithoutControlsTest, KeepsMarkersInFrontOfText) {
  EXPECT_EQ(WithoutControls("\xE2\x80\xA2 First point\n2. Second\n", {}),
            "\xE2\x80\xA2 First point\n2. Second\n");
}

TEST(WithoutControlsTest, KeepsTextThatOnlyMentionsALabel) {
  EXPECT_EQ(WithoutControls("Press Copy response to clipboard to copy.\n",
                            {"Copy response to clipboard"}),
            "Press Copy response to clipboard to copy.\n");
}

TEST(QuotedReplyTest, QuotesEachLineAboveTheReply) {
  EXPECT_EQ(
      QuotedReply("First line.\r\n\r\nSecond line.\r\n", "Agreed.", false),
      "> First line.\n>\n> Second line.\n\nAgreed.");
}

TEST(QuotedReplyTest, NothingSelectedIsJustTheReply) {
  EXPECT_EQ(QuotedReply("", "Agreed.", false), "Agreed.");
  EXPECT_EQ(QuotedReply(" \r\n\t", "Agreed.", false), "Agreed.");
}

TEST(QuotedReplyTest, KeepsIndentationInsideTheSelection) {
  EXPECT_EQ(QuotedReply("\n  if (x) {\n    y();\n  }\n", "Why?", false),
            ">   if (x) {\n>     y();\n>   }\n\nWhy?");
}

TEST(QuotedReplyTest, RepliesInARowAreSeparatedByBlankLines) {
  const auto pasted = QuotedReply("Claim one.", "Yes.", false) + ' ' +
                      QuotedReply("Claim two.", "No.", true) + ' ' +
                      QuotedReply("", "Also this.", true);
  EXPECT_EQ(pasted,
            "> Claim one.\n\nYes. \n\n> Claim two.\n\nNo. \n\nAlso this.");
}

}  // namespace
}  // namespace sotto
