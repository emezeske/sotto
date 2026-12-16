#include "transcriber.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <vector>

#include "testing/test_audio.h"

namespace sotto {
namespace {

using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

constexpr auto kBlockSamples = size_t{kSampleRate / 50};
constexpr auto kLoadTimeout = std::chrono::seconds{60};
constexpr auto kResultTimeout = std::chrono::seconds{30};

struct Partial {
  uint64_t utterance_id = 0;
  std::string final_text;
  std::string provisional_text;
};

// What the transcriber's callbacks report, read from the test thread.
class Results {
 public:
  void SetReady(bool loaded) {
    {
      const auto lock = std::scoped_lock{mutex_};
      loaded_ = loaded;
    }
    changed_.notify_all();
  }

  void Add(uint64_t utterance_id, UtteranceResult result) {
    {
      const auto lock = std::scoped_lock{mutex_};
      results_.emplace_back(utterance_id, std::move(result.text));
    }
    changed_.notify_all();
  }

  void AddSilence(uint64_t utterance_id, bool heard_speech) {
    {
      const auto lock = std::scoped_lock{mutex_};
      silences_.emplace_back(utterance_id, heard_speech);
    }
    changed_.notify_all();
  }

  // The silences reported so far, once there is one or the timeout has
  // passed.
  [[nodiscard]] std::vector<std::pair<uint64_t, bool>> WaitForSilence() {
    auto lock = std::unique_lock{mutex_};
    changed_.wait_for(lock, kResultTimeout,
                      [this] { return !silences_.empty(); });
    return silences_;
  }

  [[nodiscard]] std::vector<std::pair<uint64_t, bool>> Silences() {
    const auto lock = std::scoped_lock{mutex_};
    return silences_;
  }

  void AddPartial(Partial partial) {
    {
      const auto lock = std::scoped_lock{mutex_};
      partials_.push_back(std::move(partial));
    }
    changed_.notify_all();
  }

  [[nodiscard]] std::vector<Partial> Partials() {
    const auto lock = std::scoped_lock{mutex_};
    return partials_;
  }

  // The first partial whose provisional text contains text, once there is
  // one or the timeout has passed.
  [[nodiscard]] std::optional<Partial> WaitForProvisional(
      std::string_view text) {
    const auto matches = [text](const Partial& partial) {
      return partial.provisional_text.find(text) != std::string::npos;
    };
    auto lock = std::unique_lock{mutex_};
    changed_.wait_for(lock, kResultTimeout, [this, &matches] {
      return std::ranges::any_of(partials_, matches);
    });
    const auto found = std::ranges::find_if(partials_, matches);
    if (found == partials_.end()) {
      return std::nullopt;
    }
    return *found;
  }

  // Every provisional text so far.
  [[nodiscard]] std::vector<std::string> ProvisionalTexts() {
    const auto lock = std::scoped_lock{mutex_};
    auto texts = std::vector<std::string>{};
    for (const auto& partial : partials_) {
      if (!partial.provisional_text.empty()) {
        texts.push_back(partial.provisional_text);
      }
    }
    return texts;
  }

  [[nodiscard]] std::optional<bool> WaitUntilReady() {
    auto lock = std::unique_lock{mutex_};
    changed_.wait_for(lock, kLoadTimeout,
                      [this] { return loaded_.has_value(); });
    return loaded_;
  }

  // The results so far, once there are at least count of them or the
  // timeout has passed.
  [[nodiscard]] std::vector<std::pair<uint64_t, std::string>> WaitForCount(
      size_t count) {
    auto lock = std::unique_lock{mutex_};
    changed_.wait_for(lock, kResultTimeout,
                      [this, count] { return results_.size() >= count; });
    return results_;
  }

 private:
  std::mutex mutex_;
  std::condition_variable changed_;
  std::optional<bool> loaded_;
  std::vector<std::pair<uint64_t, std::string>> results_;
  std::vector<Partial> partials_;
  std::vector<std::pair<uint64_t, bool>> silences_;
};

class TranscriberTest : public ::testing::Test {
 protected:
  void SetUp() override {
    transcriber_ = std::make_unique<Transcriber>(
        testing::TestConfig(),
        Transcriber::Callbacks{
            .on_ready = [this](bool loaded) { results_.SetReady(loaded); },
            .on_partial =
                [this](uint64_t utterance_id, std::string final_text,
                       std::string provisional_text) {
                  results_.AddPartial({utterance_id, std::move(final_text),
                                       std::move(provisional_text)});
                },
            .on_result =
                [this](uint64_t utterance_id, UtteranceResult result) {
                  results_.Add(utterance_id, std::move(result));
                },
            .on_silence =
                [this](uint64_t utterance_id, bool heard_speech) {
                  results_.AddSilence(utterance_id, heard_speech);
                }});
    const auto loaded = results_.WaitUntilReady();
    ASSERT_TRUE(loaded.has_value()) << "the models did not load in time";
    ASSERT_TRUE(*loaded)
        << "run `cmake -P scripts/fetch-models.cmake` from the repo root";
  }

  void Push(const std::vector<float>& samples, size_t begin, size_t end) {
    for (auto offset = begin; offset < end; offset += kBlockSamples) {
      transcriber_->PushAudio(samples.data() + offset,
                              std::min(kBlockSamples, end - offset));
    }
  }

  Results results_;
  // Declared after results_, which its callbacks write, so it is joined
  // first.
  std::unique_ptr<Transcriber> transcriber_;
};

TEST_F(TranscriberTest, DeliversTheUtterancesResult) {
  const auto samples = testing::SampleSentence();
  transcriber_->Begin(7);
  Push(samples, 0, samples.size());
  transcriber_->End();

  const auto results = results_.WaitForCount(1);
  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results[0].first, 7U);
  EXPECT_THAT(results[0].second, HasSubstr(testing::kSampleSecondPhrase));
}

// The sample sentence pauses after its first phrase, which is reported before
// the utterance ends, without the last.
TEST_F(TranscriberTest, ReportsTextAtEachPause) {
  const auto samples = testing::SampleSentence();
  transcriber_->Begin(3);
  Push(samples, 0, samples.size());
  transcriber_->End();
  ASSERT_EQ(results_.WaitForCount(1).size(), 1U);

  const auto partials = results_.Partials();
  for (const auto& partial : partials) {
    EXPECT_EQ(partial.utterance_id, 3U);
  }
  const auto first_final = std::ranges::find_if(
      partials,
      [](const Partial& partial) { return !partial.final_text.empty(); });
  ASSERT_NE(first_final, partials.end());
  EXPECT_THAT(first_final->final_text, HasSubstr(testing::kSampleFirstPhrase));
  EXPECT_THAT(first_final->final_text,
              Not(HasSubstr(testing::kSampleSecondPhrase)));
}

// A preview of the first phrase that finishes after the pause decoded it is
// stale; showing it would print the phrase twice.
TEST_F(TranscriberTest, DropsPreviewsOfAudioAlreadyDecoded) {
  const auto samples = testing::SampleSentence();
  // Pushed at once, the first phrase ("Well, I don't wish...") is decoded at
  // its pause while its first preview is still running. 6.5 s ends inside
  // the last phrase, "It is certainly very like the old portrait".
  transcriber_->Begin(4);
  Push(samples, 0, size_t{kSampleRate} * 13 / 2);
  // A preview of the last phrase means every earlier one has come back.
  const auto last_phrase = results_.WaitForProvisional("certainly");
  transcriber_->End();
  ASSERT_TRUE(last_phrase.has_value());

  const auto partials = results_.Partials();
  const auto first_final = std::ranges::find_if(
      partials,
      [](const Partial& partial) { return !partial.final_text.empty(); });
  ASSERT_NE(first_final, partials.end());
  for (auto partial = first_final; partial != partials.end(); ++partial) {
    EXPECT_THAT(partial->provisional_text, Not(HasSubstr("Well")));
  }
}

// Before any pause, the phrase being spoken is shown as provisional text.
TEST_F(TranscriberTest, PreviewsThePhraseBeingSpoken) {
  const auto samples = testing::SampleSentence();
  // "Well, I don't wish to see it" is spoken by 2 s, before the first pause.
  transcriber_->Begin(5);
  Push(samples, 0, size_t{kSampleRate} * 2);

  const auto preview = results_.WaitForProvisional("Well");
  transcriber_->End();
  ASSERT_TRUE(preview.has_value());
  EXPECT_EQ(preview->utterance_id, 5U);
  EXPECT_THAT(preview->final_text, IsEmpty());
  // The 0.55 s of near-silence before the first word is never previewed on
  // its own; Parakeet makes "Mm-hmm." of it.
  for (const auto& text : results_.ProvisionalTexts()) {
    EXPECT_THAT(text, Not(HasSubstr("Mm-hmm")));
  }
}

// A hands-free dictation ends at a pause: silence after speech, a second
// longer than the pause, is reported once, as silence after speech.
TEST_F(TranscriberTest, ReportsAPauseAfterSpeech) {
  const auto samples = testing::SampleSentence();
  const auto pause_milliseconds =
      testing::TestConfig().hands_free_pause_milliseconds + 1000;
  const auto silence = std::vector<float>(
      static_cast<size_t>(pause_milliseconds) * kSampleRate / 1000, 0.0F);
  transcriber_->Begin(8);
  Push(samples, 0, samples.size());
  Push(silence, 0, silence.size());
  const auto silences = results_.WaitForSilence();
  transcriber_->End();
  ASSERT_EQ(silences.size(), 1U);
  EXPECT_EQ(silences[0].first, 8U);
  EXPECT_TRUE(silences[0].second);
}

// The pauses inside the sample sentence (0.35 s and 0.6 s) are breaths, not
// the end of the dictation.
TEST_F(TranscriberTest, ShortPausesAreNotReported) {
  const auto samples = testing::SampleSentence();
  transcriber_->Begin(9);
  Push(samples, 0, samples.size());
  transcriber_->End();
  ASSERT_EQ(results_.WaitForCount(1).size(), 1U);
  EXPECT_TRUE(results_.Silences().empty());
}

// A tap that is followed by nothing is reported as silence without speech,
// so it can be cancelled.
TEST_F(TranscriberTest, ReportsNoSpeech) {
  const auto config = testing::TestConfig();
  const auto silence = std::vector<float>(
      static_cast<size_t>(config.hands_free_no_speech_milliseconds) *
              kSampleRate / 1000 +
          kSampleRate,
      0.0F);
  transcriber_->Begin(10);
  Push(silence, 0, silence.size());
  const auto silences = results_.WaitForSilence();
  transcriber_->End();
  ASSERT_EQ(silences.size(), 1U);
  EXPECT_EQ(silences[0].first, 10U);
  EXPECT_FALSE(silences[0].second);
}

TEST_F(TranscriberTest, CancelledUtteranceDeliversNothing) {
  const auto samples = testing::SampleSentence();
  transcriber_->Begin(1);
  Push(samples, 0, samples.size());
  transcriber_->Cancel();
  transcriber_->Begin(2);
  Push(samples, 0, samples.size());
  transcriber_->End();

  // Results arrive in queue order, so a result for the cancelled utterance
  // would arrive before the second one.
  const auto results = results_.WaitForCount(1);
  ASSERT_EQ(results.size(), 1U);
  EXPECT_EQ(results[0].first, 2U);
}

// Audio pushed before Begin() is kept as pre-roll, so a word spoken just
// before the key press is not lost; audio from long before is not.
TEST_F(TranscriberTest, KeepsOnlyRecentAudioFromBeforeBegin) {
  const auto samples = testing::SampleSentence();
  const auto pause = std::vector<float>(kSampleRate, 0.0F);
  // The sentence opens with "Well" from 0.55 s to 0.70 s, inside the last
  // 300 ms (the default pre-roll) before this point.
  const auto split = size_t{kSampleRate * 3 / 4};

  Push(samples, 0, split);
  transcriber_->Begin(1);
  Push(samples, split, samples.size());
  transcriber_->End();

  // Here the whole first phrase, "Well ... observed Phebe", and a second of
  // silence come before Begin(), so it falls out of the pre-roll. "Well"
  // alone would not do: kept or not, it is too short for the VAD.
  const auto first_pause = size_t{kSampleRate * 63 / 20};
  Push(samples, 0, first_pause);
  Push(pause, 0, pause.size());
  transcriber_->Begin(2);
  Push(samples, first_pause, samples.size());
  transcriber_->End();

  const auto results = results_.WaitForCount(2);
  ASSERT_EQ(results.size(), 2U);
  EXPECT_THAT(results[0].second, HasSubstr("Well"));
  EXPECT_THAT(results[1].second, HasSubstr(testing::kSampleSecondPhrase));
  EXPECT_THAT(results[1].second, Not(HasSubstr(testing::kSampleFirstPhrase)));
}

}  // namespace
}  // namespace sotto
