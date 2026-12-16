#include "utterance_recognizer.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <memory>
#include <vector>

#include "speech_models.h"
#include "testing/test_audio.h"

namespace sotto {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;

constexpr auto kBlockSamples = size_t{kSampleRate / 50};

class UtteranceRecognizerTest : public ::testing::Test {
 protected:
  // Loading takes over a second, so the suite shares one copy.
  static void SetUpTestSuite() {
    models_ = SpeechModels::Load(testing::TestConfig());
  }
  static void TearDownTestSuite() { models_.reset(); }

  void SetUp() override {
    ASSERT_NE(models_, nullptr)
        << "run `cmake -P scripts/fetch-models.cmake` from the repo root";
    recognizer_ =
        std::make_unique<UtteranceRecognizer>(testing::TestConfig(), *models_);
  }

  // Feeds samples in capture-sized blocks, as live dictation does.
  void AppendInBlocks(const std::vector<float>& samples) {
    for (auto offset = size_t{0}; offset < samples.size();
         offset += kBlockSamples) {
      recognizer_->Append(samples.data() + offset,
                          std::min(kBlockSamples, samples.size() - offset));
    }
  }

  UtteranceResult Transcribe(const std::vector<float>& samples) {
    recognizer_->Begin({});
    AppendInBlocks(samples);
    return recognizer_->Finish();
  }

  inline static std::unique_ptr<SpeechModels> models_;
  std::unique_ptr<UtteranceRecognizer> recognizer_;
};

TEST_F(UtteranceRecognizerTest, TranscribesEachSegment) {
  const auto samples = testing::SampleSentence();
  const auto result = Transcribe(samples);
  EXPECT_THAT(result.text, HasSubstr(testing::kSampleFirstPhrase));
  EXPECT_THAT(result.text, HasSubstr(testing::kSampleSecondPhrase));
  EXPECT_GE(result.segment_count, 2);
  EXPECT_EQ(result.audio.size(), samples.size());
}

// Segment positions count from the VAD's last reset; without the reset in
// Begin(), every utterance after the first would slice the wrong audio.
TEST_F(UtteranceRecognizerTest, LaterUtterancesMatchTheFirst) {
  const auto samples = testing::SampleSentence();
  const auto first = Transcribe(samples);
  const auto second = Transcribe(samples);
  const auto third = Transcribe(samples);
  // The suite shares one VAD, so even the first utterance here follows
  // another test's; empty texts would match each other.
  EXPECT_THAT(first.text, HasSubstr(testing::kSampleSecondPhrase));
  EXPECT_EQ(second.text, first.text);
  EXPECT_EQ(third.text, first.text);
}

TEST_F(UtteranceRecognizerTest, KeepsTextOnBothSidesOfALongPause) {
  const auto sentence = testing::SampleSentence();
  auto samples = sentence;
  samples.insert(samples.end(), size_t{kSampleRate} * 2, 0.0F);
  samples.insert(samples.end(), sentence.begin(), sentence.end());
  const auto single = Transcribe(sentence);
  const auto result = Transcribe(samples);
  EXPECT_EQ(result.segment_count, 2 * single.segment_count);
  const auto first = result.text.find(testing::kSampleSecondPhrase);
  ASSERT_NE(first, std::string::npos);
  EXPECT_NE(result.text.find(testing::kSampleSecondPhrase, first + 1),
            std::string::npos)
      << result.text;
}

TEST_F(UtteranceRecognizerTest, SilenceGivesNoText) {
  const auto result =
      Transcribe(std::vector<float>(size_t{kSampleRate} * 2, 0.0F));
  EXPECT_THAT(result.text, IsEmpty());
  EXPECT_EQ(result.segment_count, 0);
}

// Room noise with no speech in it, as from a key held by accident. Decoded
// whole, Parakeet makes words of it ("Then, then, then."), which would be
// pasted.
TEST_F(UtteranceRecognizerTest, NearSilenceGivesNoText) {
  const auto sentence = testing::SampleSentence();
  // The 0.5 s before the sample's first word, three times over.
  const auto opening = std::vector<float>(sentence.begin(),
                                          sentence.begin() + (kSampleRate / 2));
  auto samples = std::vector<float>{};
  for (auto repeat = 0; repeat < 3; ++repeat) {
    samples.insert(samples.end(), opening.begin(), opening.end());
  }
  const auto result = Transcribe(samples);
  EXPECT_THAT(result.text, IsEmpty());
}

TEST_F(UtteranceRecognizerTest, PrerollIsPartOfTheUtterance) {
  const auto samples = testing::SampleSentence();
  const auto whole = Transcribe(samples);

  const auto split = static_cast<ptrdiff_t>(kSampleRate);
  recognizer_->Begin(
      std::vector<float>(samples.begin(), samples.begin() + split));
  AppendInBlocks(std::vector<float>(samples.begin() + split, samples.end()));
  const auto with_preroll = recognizer_->Finish();
  EXPECT_THAT(whole.text, HasSubstr(testing::kSampleFirstPhrase));
  EXPECT_EQ(with_preroll.text, whole.text);
}

TEST(IsLikelyNoiseTest, ShortLoneFillersAreNoise) {
  EXPECT_TRUE(IsLikelyNoise("Okay.", 0.4));
  EXPECT_TRUE(IsLikelyNoise("Mm.", 0.3));
  EXPECT_TRUE(IsLikelyNoise("Uh", 0.25));
  EXPECT_TRUE(IsLikelyNoise("Mm-hmm.", 0.5));
}

TEST(IsLikelyNoiseTest, WordsAndLongerSoundsAreSpeech) {
  EXPECT_FALSE(IsLikelyNoise("Okay.", 0.9));
  EXPECT_FALSE(IsLikelyNoise("Okay, sounds good.", 0.5));
  EXPECT_FALSE(IsLikelyNoise("Yes.", 0.3));
  EXPECT_FALSE(IsLikelyNoise("Thank you.", 0.5));
}

}  // namespace
}  // namespace sotto
