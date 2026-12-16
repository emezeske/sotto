#include "ogg_opus.h"

#include <gtest/gtest.h>
#include <opus.h>

#include <cmath>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <vector>

#include "config.h"
#include "testing/temp_directory.h"
#include "testing/test_audio.h"

namespace sotto {
namespace {

struct Page {
  uint8_t flags = 0;
  uint64_t granule_position = 0;
  std::vector<std::vector<uint8_t>> packets;
};

// Ogg's CRC, written independently of the writer's, bit by bit.
uint32_t BitwiseOggCrc(const uint8_t* bytes, size_t size) {
  auto crc = uint32_t{0};
  for (auto index = size_t{0}; index < size; ++index) {
    crc ^= static_cast<uint32_t>(bytes[index]) << 24U;
    for (auto bit = 0; bit < 8; ++bit) {
      crc = (crc & 0x80000000U) != 0 ? (crc << 1U) ^ 0x04C11DB7U : crc << 1U;
    }
  }
  return crc;
}

// Parses every page, failing the test on a malformed one. Each page here
// holds whole packets, which the writer guarantees.
std::vector<Page> ReadPages(const std::filesystem::path& path) {
  auto stream = std::ifstream{path, std::ios::binary};
  const auto bytes = std::vector<uint8_t>(
      std::istreambuf_iterator<char>{stream}, std::istreambuf_iterator<char>{});
  auto pages = std::vector<Page>{};
  auto offset = size_t{0};
  while (offset < bytes.size()) {
    EXPECT_EQ(std::memcmp(bytes.data() + offset, "OggS", 4), 0);
    auto page = Page{};
    page.flags = bytes[offset + 5];
    std::memcpy(&page.granule_position, bytes.data() + offset + 6, 8);
    auto stored_crc = uint32_t{0};
    std::memcpy(&stored_crc, bytes.data() + offset + 22, 4);
    const auto segment_count = bytes[offset + 26];
    const auto* lacing = bytes.data() + offset + 27;
    auto body_size = size_t{0};
    for (auto index = 0; index < segment_count; ++index) {
      body_size += lacing[index];
    }
    const auto page_size = 27 + segment_count + body_size;
    auto zeroed = std::vector<uint8_t>(bytes.data() + offset,
                                       bytes.data() + offset + page_size);
    std::memset(zeroed.data() + 22, 0, 4);
    EXPECT_EQ(BitwiseOggCrc(zeroed.data(), zeroed.size()), stored_crc);

    auto body = bytes.data() + offset + 27 + segment_count;
    auto packet = std::vector<uint8_t>{};
    for (auto index = 0; index < segment_count; ++index) {
      packet.insert(packet.end(), body, body + lacing[index]);
      body += lacing[index];
      if (lacing[index] < 255) {
        page.packets.push_back(std::move(packet));
        packet.clear();
      }
    }
    pages.push_back(std::move(page));
    offset += page_size;
  }
  return pages;
}

TEST(OggOpusTest, RoundTripsSpeech) {
  const auto directory = testing::ScopedTempDirectory{};
  const auto path = directory.path() / "speech.opus";
  const auto samples = testing::SampleSentence();
  ASSERT_TRUE(WriteOggOpus(path, samples));

  // About an eighth of 16-bit WAV, or better.
  EXPECT_LT(std::filesystem::file_size(path), samples.size() * 2 / 6);

  const auto pages = ReadPages(path);
  ASSERT_GE(pages.size(), 3U);
  EXPECT_EQ(pages.front().flags, 0x02);
  EXPECT_EQ(pages.back().flags, 0x04);
  ASSERT_EQ(pages[0].packets.size(), 1U);
  const auto& head = pages[0].packets[0];
  ASSERT_EQ(head.size(), 19U);
  EXPECT_EQ(std::memcmp(head.data(), "OpusHead", 8), 0);
  auto pre_skip = uint16_t{0};
  std::memcpy(&pre_skip, head.data() + 10, 2);
  EXPECT_EQ(pages.back().granule_position,
            pre_skip + (samples.size() * (48000 / kSampleRate)));

  auto error = OPUS_OK;
  auto* decoder = opus_decoder_create(kSampleRate, 1, &error);
  ASSERT_EQ(error, OPUS_OK);
  auto decoded = std::vector<float>{};
  auto frame = std::vector<float>(kSampleRate / 50);
  for (auto page = size_t{2}; page < pages.size(); ++page) {
    for (const auto& packet : pages[page].packets) {
      const auto count = opus_decode_float(
          decoder, packet.data(), static_cast<opus_int32>(packet.size()),
          frame.data(), static_cast<int>(frame.size()), 0);
      ASSERT_GT(count, 0);
      decoded.insert(decoded.end(), frame.begin(), frame.begin() + count);
    }
  }
  opus_decoder_destroy(decoder);

  // Drop the encoder's delay (pre-skip is in 48 kHz samples), then the
  // decoded audio must cover the original and match it closely.
  const auto delay = static_cast<size_t>(pre_skip / (48000 / kSampleRate));
  ASSERT_GE(decoded.size(), delay + samples.size());
  auto product = 0.0;
  auto original_energy = 0.0;
  auto decoded_energy = 0.0;
  for (auto index = size_t{0}; index < samples.size(); ++index) {
    const auto original = static_cast<double>(samples[index]);
    const auto restored = static_cast<double>(decoded[delay + index]);
    product += original * restored;
    original_energy += original * original;
    decoded_energy += restored * restored;
  }
  const auto correlation =
      product / std::sqrt(original_energy * decoded_energy);
  EXPECT_GT(correlation, 0.9);
}

TEST(OggOpusTest, WritesAnEmptyRecording) {
  const auto directory = testing::ScopedTempDirectory{};
  const auto path = directory.path() / "empty.opus";
  ASSERT_TRUE(WriteOggOpus(path, std::vector<float>{}));
  const auto pages = ReadPages(path);
  ASSERT_GE(pages.size(), 3U);
  EXPECT_EQ(pages.back().flags, 0x04);
}

}  // namespace
}  // namespace sotto
