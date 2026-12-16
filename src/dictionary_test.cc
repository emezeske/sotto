#include "dictionary.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>

#include "testing/temp_directory.h"

namespace sotto {
namespace {

constexpr auto kSample = R"(# A comment line.
Parakeet <- Parakit, Paraket
GitHub <- Git Hub, git hub
EWI <- Iwi
Markdown

  Silero   <-  Cilero ,  , cilero's
)";

TEST(DictionaryTest, ParsesTermsAndSkipsCommentsAndBlanks) {
  EXPECT_EQ(Dictionary::Parse(kSample).TermCount(), 5U);
  EXPECT_EQ(Dictionary::Parse("").TermCount(), 0U);
}

TEST(DictionaryTest, ReplacesMishearingsIgnoringCase) {
  const auto dictionary = Dictionary::Parse(kSample);
  EXPECT_EQ(dictionary.Apply("I think parakit and PARAKET are fine."),
            "I think Parakeet and Parakeet are fine.");
  EXPECT_EQ(dictionary.Apply("Ask Cilero."), "Ask Silero.");
}

TEST(DictionaryTest, ReplacesOnlyWholeWords) {
  const auto dictionary = Dictionary::Parse(kSample);
  EXPECT_EQ(dictionary.Apply("Kiwis and Iwiland"), "Kiwis and Iwiland");
  EXPECT_EQ(dictionary.Apply("An Iwi, then Iwis."), "An EWI, then Iwis.");
}

TEST(DictionaryTest, KeepsPossessivesAndPunctuation) {
  const auto dictionary = Dictionary::Parse(kSample);
  EXPECT_EQ(dictionary.Apply("Parakit's UI (Parakit)!"),
            "Parakeet's UI (Parakeet)!");
}

TEST(DictionaryTest, LongestMishearingWins) {
  const auto dictionary = Dictionary::Parse(kSample);
  // "cilero's" is listed itself; it must not become "Silero's" by way of
  // "Cilero" followed by "'s".
  EXPECT_EQ(dictionary.Apply("cilero's API"), "Silero API");
  EXPECT_EQ(dictionary.Apply("the Git Hub query"), "the GitHub query");
}

TEST(DictionaryTest, LeavesTextWithoutMishearingsAlone) {
  const auto dictionary = Dictionary::Parse(kSample);
  const auto text = std::string{"Nothing to see here, caf\xC3\xA9."};
  EXPECT_EQ(dictionary.Apply(text), text);
  EXPECT_EQ(dictionary.Apply(""), "");
}

TEST(DictionaryTest, FileReloadsWhenItChanges) {
  const auto directory = testing::ScopedTempDirectory{};
  const auto path = directory.path() / "dictionary.txt";
  std::ofstream{path} << "Parakeet <- Parakit\n";
  auto file = DictionaryFile{path};
  EXPECT_EQ(file.Current().Apply("Parakit"), "Parakeet");

  std::ofstream{path} << "Sotto <- Soto\n";
  // A distinct write time, whatever the file system's resolution.
  std::filesystem::last_write_time(
      path, std::filesystem::last_write_time(path) + std::chrono::seconds{2});
  EXPECT_EQ(file.Current().Apply("Parakit Soto"), "Parakit Sotto");
}

TEST(DictionaryTest, MissingFileGivesNoReplacements) {
  const auto directory = testing::ScopedTempDirectory{};
  auto file = DictionaryFile{directory.path() / "missing.txt"};
  EXPECT_EQ(file.Current().Apply("Parakit"), "Parakit");
}

// The repo's own dictionary.txt fixes the mishearings measured on Wispr Flow
// recordings.
TEST(DictionaryTest, RepositoryDictionaryFixesKnownMishearings) {
  const auto dictionary = Dictionary::Load(SOTTO_DICTIONARY_FILE);
  EXPECT_GT(dictionary.TermCount(), 100U);
  EXPECT_EQ(dictionary.Apply("Parakit and Cilero and Git Hub"),
            "Parakeet and Silero and GitHub");
  EXPECT_EQ(dictionary.Apply("add an agents.markdown rule"),
            "add an AGENTS.md rule");
}

}  // namespace
}  // namespace sotto
