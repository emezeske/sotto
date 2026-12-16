#include "speech_models.h"

#include <gmock/gmock.h>
#include <gtest/gtest.h>

#include <fstream>
#include <iterator>

#include "testing/temp_directory.h"
#include "testing/test_audio.h"

namespace sotto {
namespace {

using ::testing::ElementsAre;
using ::testing::HasSubstr;
using ::testing::IsEmpty;
using ::testing::Not;

std::string ModelTokens() {
  auto stream = std::ifstream{testing::TestConfig().models_directory /
                                  "sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8" /
                                  "tokens.txt",
                              std::ios::binary};
  return {std::istreambuf_iterator<char>{stream},
          std::istreambuf_iterator<char>{}};
}

// The splits of the single words are Parakeet's own, from its greedy decodes
// of recordings that hold them; the highest-score split of the same pieces,
// as sherpa-onnx makes with a vocabulary scored by negated id, gives
// "F ab le", "F ir est ore", "L igh th ou se" and "s ome th ing".
TEST(SpeechModelsTest, HotwordsAreSplitAsTheModelSplitsWords) {
  const auto hotwords = MakeHotwords(
      {"Fable", "Firestore", "Lighthouse", "something", "Evan Mezeske"},
      ModelTokens());
  EXPECT_EQ(hotwords.text,
            "\xE2\x96\x81"
            "F able\n"
            "\xE2\x96\x81"
            "F ire st ore\n"
            "\xE2\x96\x81"
            "L ight h ou se\n"
            "\xE2\x96\x81"
            "something\n"
            "\xE2\x96\x81"
            "E v an \xE2\x96\x81M e z es ke\n");
  EXPECT_THAT(hotwords.left_out, IsEmpty());
}

TEST(SpeechModelsTest, HotwordsLeaveOutTermsSherpaOnnxWouldRefuse) {
  const auto hotwords =
      MakeHotwords({"C++", "moir\xC3\xA9", "a:b", "dB/oct"}, ModelTokens());
  EXPECT_EQ(hotwords.text,
            "\xE2\x96\x81mo ir \xC3\xA9\n"
            "\xE2\x96\x81"
            "d B / o ct\n");
  EXPECT_THAT(hotwords.left_out, ElementsAre("C++", "a:b"));
}

// Proves the dictionary's terms reach the decoder: biased toward "Phoebe",
// the sample sentence's "Phebe" changes.
TEST(SpeechModelsTest, DictionaryTermsBiasTheDecoding) {
  const auto directory = testing::ScopedTempDirectory{};
  const auto dictionary = directory.path() / "dictionary.txt";
  std::ofstream{dictionary} << "Phoebe\n";
  const auto samples = testing::SampleSentence();

  auto config = testing::TestConfig();
  const auto unbiased = SpeechModels::Load(config);
  ASSERT_NE(unbiased, nullptr);
  EXPECT_THAT(unbiased->Decode(samples.data(), samples.size()),
              HasSubstr("Phebe"));

  config.dictionary_file = dictionary;
  const auto biased = SpeechModels::Load(config);
  ASSERT_NE(biased, nullptr);
  const auto text = biased->Decode(samples.data(), samples.size());
  EXPECT_THAT(text, HasSubstr("Phoebe"));
  EXPECT_THAT(text, Not(HasSubstr("Phebe")));
}

}  // namespace
}  // namespace sotto
