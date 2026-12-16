#include "wav_file.h"

#include <gtest/gtest.h>

#include <cstdint>
#include <fstream>
#include <vector>

#include "testing/temp_directory.h"

namespace sotto {
namespace {

TEST(WavFileTest, RoundTripsSamples) {
  const auto directory = testing::ScopedTempDirectory{};
  const auto path = directory.path() / "round_trip.wav";
  const auto written = std::vector<float>{0.0F, 0.5F, -0.5F, 1.0F, -1.0F};
  ASSERT_TRUE(WriteWav(path, written));

  const auto read = ReadWav(path);
  ASSERT_TRUE(read.has_value());
  ASSERT_EQ(read->size(), written.size());
  for (auto index = size_t{0}; index < written.size(); ++index) {
    EXPECT_NEAR((*read)[index], written[index], 1.0F / 32767.0F) << index;
  }
}

TEST(WavFileTest, RejectsOtherSampleRates) {
  const auto directory = testing::ScopedTempDirectory{};
  const auto path = directory.path() / "44100.wav";
  ASSERT_TRUE(WriteWav(path, std::vector<float>(100, 0.0F)));
  {
    // The sample rate is the 32-bit field at byte 24.
    auto stream =
        std::fstream{path, std::ios::in | std::ios::out | std::ios::binary};
    stream.seekp(24);
    const auto sample_rate = uint32_t{44100};
    stream.write(reinterpret_cast<const char*>(&sample_rate),
                 sizeof(sample_rate));
  }
  EXPECT_FALSE(ReadWav(path).has_value());
}

TEST(WavFileTest, RejectsFilesThatAreNotWav) {
  const auto directory = testing::ScopedTempDirectory{};
  const auto path = directory.path() / "text.wav";
  std::ofstream{path} << "not a wav file at all";
  EXPECT_FALSE(ReadWav(path).has_value());
  EXPECT_FALSE(ReadWav(directory.path() / "missing.wav").has_value());
}

}  // namespace
}  // namespace sotto
