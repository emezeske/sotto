#include "history.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <chrono>
#include <filesystem>
#include <format>
#include <fstream>
#include <optional>
#include <string>
#include <vector>

#include "testing/temp_directory.h"

namespace sotto {
namespace {

using ::testing::HasSubstr;

TEST(HistoryTest, JsonStringEscapes) {
  EXPECT_EQ(JsonString("plain"), "\"plain\"");
  EXPECT_EQ(JsonString("say \"hi\"\\now"), R"("say \"hi\"\\now")");
  EXPECT_EQ(JsonString("a\nb\tc\rd"), R"("a\nb\tc\rd")");
  EXPECT_EQ(JsonString(std::string_view{"\x01", 1}), R"("\u0001")");
  EXPECT_EQ(JsonString("caf\xC3\xA9"), "\"caf\xC3\xA9\"");
}

TEST(HistoryTest, JsonStringFieldReadsWhatJsonStringWrites) {
  for (const auto* text :
       {"plain", R"(say "hi"\now)", "a\nb\tc\rd", "\x01", "caf\xC3\xA9", ""}) {
    const auto json =
        std::format(R"({{"id":"x","text":{},"n":1}})", JsonString(text));
    EXPECT_EQ(JsonStringField(json, "text"), std::optional<std::string>{text})
        << json;
  }
}

TEST(HistoryTest, JsonStringFieldDecodesUnicodeEscapes) {
  EXPECT_EQ(JsonStringField(R"({"text":"caf\u00e9 \ud83c\udfb5"})", "text"),
            std::optional<std::string>{"caf\xC3\xA9 \xF0\x9F\x8E\xB5"});
}

TEST(HistoryTest, JsonStringFieldRejectsMissingOrBrokenValues) {
  EXPECT_FALSE(JsonStringField(R"({"other":"x"})", "text").has_value());
  EXPECT_FALSE(JsonStringField(R"({"text":"unterminated)", "text").has_value());
  EXPECT_FALSE(JsonStringField(R"({"text":"bad \q"})", "text").has_value());
}

TEST(HistoryTest, RecentKeepsTheLatestNewestFirstAcrossRestarts) {
  const auto directory = testing::ScopedTempDirectory{};
  {
    auto history = History{directory.path()};
    EXPECT_TRUE(history.Recent().empty());
    for (auto index = 0; index < 12; ++index) {
      history.Record({.text = std::format("dictation {}", index)});
    }
    ASSERT_EQ(history.Recent().size(), History::kRecentCount);
    EXPECT_EQ(history.Recent().front(), "dictation 11");
    EXPECT_EQ(history.Recent().back(), "dictation 2");
  }
  const auto reopened = History{directory.path()};
  ASSERT_EQ(reopened.Recent().size(), History::kRecentCount);
  EXPECT_EQ(reopened.Recent().front(), "dictation 11");
  EXPECT_EQ(reopened.Recent().back(), "dictation 2");
}

TEST(HistoryTest, RecordWritesAudioAndOneLine) {
  const auto directory = testing::ScopedTempDirectory{};
  auto history = History{directory.path()};
  const auto audio = std::vector<float>(1600, 0.25F);
  const auto id = history.Record({.app = "Code",
                                  .text = "say \"hi\"",
                                  .audio = &audio,
                                  .pasted = true,
                                  .segment_count = 1,
                                  .hold_milliseconds = 900,
                                  .finish_milliseconds = 80,
                                  .release_to_insert_milliseconds = 95});
  ASSERT_TRUE(history.Flush(std::chrono::seconds{10}));

  auto stream = std::ifstream{directory.path() / "history.jsonl"};
  auto line = std::string{};
  ASSERT_TRUE(std::getline(stream, line));
  EXPECT_THAT(line, HasSubstr(std::format(R"("id":"{}")", id)));
  EXPECT_THAT(line, HasSubstr(R"("app":"Code")"));
  EXPECT_THAT(line, HasSubstr(R"("text":"say \"hi\"")"));
  EXPECT_THAT(line, HasSubstr(R"("pasted":true,"pressedEnter":false)"));
  EXPECT_THAT(line, HasSubstr(R"("durationSeconds":0.100)"));
  EXPECT_THAT(line, HasSubstr(R"("releaseToInsertMs":95.0)"));
  auto extra = std::string{};
  EXPECT_FALSE(std::getline(stream, extra));

  const auto audio_file = directory.path() / "audio" / (id + ".opus");
  EXPECT_TRUE(std::filesystem::exists(audio_file));
  EXPECT_THAT(line, HasSubstr(std::format(R"("audio":"audio/{}.opus")", id)));
}

TEST(HistoryTest, RecordEditAppendsToEdits) {
  const auto directory = testing::ScopedTempDirectory{};
  {
    auto history = History{directory.path()};
    history.RecordEdit({.id = "20261215T120000.000Z",
                        .edited_text = "fixed text",
                        .kind = EditKind::kCorrected,
                        .end_reason = "emptied",
                        .watched_seconds = 3.5});
  }
  // The destructor wrote it.
  auto stream = std::ifstream{directory.path() / "edits.jsonl"};
  auto line = std::string{};
  ASSERT_TRUE(std::getline(stream, line));
  EXPECT_EQ(
      line,
      R"({"id":"20261215T120000.000Z","editedText":"fixed text",)"
      R"("kind":"corrected","endReason":"emptied","watchedSeconds":3.5})");
}

TEST(HistoryTest, EditWhosePasteWasNotFoundHasNoKind) {
  const auto directory = testing::ScopedTempDirectory{};
  {
    auto history = History{directory.path()};
    history.RecordEdit(
        {.id = "20261215T120000.000Z", .end_reason = "paste not found"});
  }
  auto stream = std::ifstream{directory.path() / "edits.jsonl"};
  auto line = std::string{};
  ASSERT_TRUE(std::getline(stream, line));
  EXPECT_THAT(line, HasSubstr(R"("kind":null)"));
}

}  // namespace
}  // namespace sotto
