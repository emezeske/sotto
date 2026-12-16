#include "testing/test_audio.h"

#include <gtest/gtest.h>

#include "wav_file.h"

namespace sotto::testing {

Config TestConfig() {
  auto config = Config{};
  config.models_directory = SOTTO_MODELS_DIR;
  return config;
}

std::vector<float> SampleSentence() {
  const auto path = TestConfig().models_directory /
                    "sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8" / "test_wavs" /
                    "0.wav";
  auto samples = ReadWav(path);
  EXPECT_TRUE(samples.has_value())
      << path << " is missing; run `cmake -P scripts/fetch-models.cmake`";
  return samples.value_or(std::vector<float>{});
}

}  // namespace sotto::testing
