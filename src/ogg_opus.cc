#include "ogg_opus.h"

#include <opus.h>

#include <array>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <memory>
#include <string_view>
#include <vector>

#include "config.h"
#include "log.h"

namespace sotto {

namespace {

constexpr auto kBitrate = 32000;
// 20 ms, Opus's usual frame for speech.
constexpr auto kFrameSamples = kSampleRate / 50;
// Ogg Opus counts time in 48 kHz samples whatever the input rate.
constexpr auto kGranuleScale = 48000 / kSampleRate;
constexpr auto kMaximumPacketBytes = 1500;
// A page holds up to 255 lacing values; a second of packets is well within.
constexpr auto kPacketsPerPage = 50;
constexpr auto kStreamSerial = uint32_t{0x536F7474};  // "Sott"
constexpr auto kVendor = std::string_view{"Sotto"};

constexpr uint8_t kFirstPage = 0x02;
constexpr uint8_t kLastPage = 0x04;

// Ogg's CRC-32: polynomial 0x04C11DB7, most significant bit first, no
// reflection, starting from zero.
uint32_t OggCrc(std::span<const uint8_t> bytes) {
  static const auto kTable = [] {
    auto entries = std::array<uint32_t, 256>{};
    for (auto index = uint32_t{0}; index < entries.size(); ++index) {
      auto value = index << 24U;
      for (auto bit = 0; bit < 8; ++bit) {
        value = (value & 0x80000000U) != 0 ? (value << 1U) ^ 0x04C11DB7U
                                           : value << 1U;
      }
      entries[index] = value;
    }
    return entries;
  }();
  auto crc = uint32_t{0};
  for (const auto byte : bytes) {
    crc = (crc << 8U) ^ kTable[((crc >> 24U) ^ byte) & 0xFFU];
  }
  return crc;
}

template <typename T>
void AppendLittleEndian(std::vector<uint8_t>& bytes, T value) {
  for (auto index = size_t{0}; index < sizeof(T); ++index) {
    bytes.push_back(
        static_cast<uint8_t>(static_cast<uint64_t>(value) >> (8U * index)));
  }
}

class OggWriter {
 public:
  explicit OggWriter(std::ofstream& stream) : stream_(stream) {}

  // Writes packets as one page ending at granule_position.
  void WritePage(const std::vector<std::vector<uint8_t>>& packets,
                 uint64_t granule_position,
                 uint8_t flags) {
    auto lacing = std::vector<uint8_t>{};
    for (const auto& packet : packets) {
      // A packet is split into 255-byte segments and ends with a shorter one,
      // empty if its size is a multiple of 255.
      lacing.insert(lacing.end(), packet.size() / 255, 255);
      lacing.push_back(static_cast<uint8_t>(packet.size() % 255));
    }
    auto page = std::vector<uint8_t>{'O', 'g', 'g', 'S', 0, flags};
    AppendLittleEndian(page, granule_position);
    AppendLittleEndian(page, kStreamSerial);
    AppendLittleEndian(page, sequence_++);
    AppendLittleEndian(page, uint32_t{0});  // The CRC, filled in below.
    page.push_back(static_cast<uint8_t>(lacing.size()));
    page.insert(page.end(), lacing.begin(), lacing.end());
    for (const auto& packet : packets) {
      page.insert(page.end(), packet.begin(), packet.end());
    }
    const auto crc = OggCrc(page);
    for (auto index = size_t{0}; index < 4; ++index) {
      page[22 + index] = static_cast<uint8_t>(crc >> (8U * index));
    }
    stream_.write(reinterpret_cast<const char*>(page.data()),
                  static_cast<std::streamsize>(page.size()));
  }

 private:
  std::ofstream& stream_;
  uint32_t sequence_ = 0;
};

struct EncoderDeleter {
  void operator()(OpusEncoder* encoder) const { opus_encoder_destroy(encoder); }
};

}  // namespace

bool WriteOggOpus(const std::filesystem::path& path,
                  std::span<const float> samples) {
  auto error = OPUS_OK;
  const auto encoder = std::unique_ptr<OpusEncoder, EncoderDeleter>{
      opus_encoder_create(kSampleRate, 1, OPUS_APPLICATION_VOIP, &error)};
  if (error != OPUS_OK || encoder == nullptr) {
    Log("Opus: creating the encoder failed: {}", opus_strerror(error));
    return false;
  }
  auto lookahead = opus_int32{0};
  error = opus_encoder_ctl(encoder.get(), OPUS_SET_BITRATE(kBitrate));
  if (error == OPUS_OK) {
    error = opus_encoder_ctl(encoder.get(), OPUS_GET_LOOKAHEAD(&lookahead));
  }
  if (error != OPUS_OK) {
    Log("Opus: configuring the encoder failed: {}", opus_strerror(error));
    return false;
  }
  // The decoder drops this much from the start: the encoder's delay.
  const auto pre_skip = static_cast<uint16_t>(lookahead * kGranuleScale);

  auto stream = std::ofstream{path, std::ios::binary};
  if (!stream) {
    Log("Opus: cannot create {}", path.string());
    return false;
  }
  auto writer = OggWriter{stream};

  auto head =
      std::vector<uint8_t>{'O', 'p', 'u', 's', 'H', 'e', 'a', 'd', 1, 1};
  AppendLittleEndian(head, pre_skip);
  AppendLittleEndian(head, static_cast<uint32_t>(kSampleRate));
  AppendLittleEndian(head, int16_t{0});  // Output gain.
  head.push_back(0);  // Mono or stereo, no mapping table.
  writer.WritePage({head}, 0, kFirstPage);

  auto tags = std::vector<uint8_t>{'O', 'p', 'u', 's', 'T', 'a', 'g', 's'};
  AppendLittleEndian(tags, static_cast<uint32_t>(kVendor.size()));
  tags.insert(tags.end(), kVendor.begin(), kVendor.end());
  AppendLittleEndian(tags, uint32_t{0});  // No user comments.
  writer.WritePage({tags}, 0, 0);

  // The audio is followed by the encoder's delay in silence, then padded to
  // whole frames, so that the decoder can produce every original sample.
  auto padded = std::vector<float>(samples.begin(), samples.end());
  padded.resize(padded.size() + static_cast<size_t>(lookahead), 0.0F);
  padded.resize(
      (padded.size() + kFrameSamples - 1) / kFrameSamples * kFrameSamples,
      0.0F);
  const auto end_granule =
      uint64_t{pre_skip} + (uint64_t{samples.size()} * kGranuleScale);

  auto packets = std::vector<std::vector<uint8_t>>{};
  auto buffer = std::array<uint8_t, kMaximumPacketBytes>{};
  auto encoded_samples = uint64_t{0};
  for (auto offset = size_t{0}; offset < padded.size();
       offset += kFrameSamples) {
    const auto bytes = opus_encode_float(
        encoder.get(), padded.data() + offset, kFrameSamples, buffer.data(),
        static_cast<opus_int32>(buffer.size()));
    if (bytes < 0) {
      Log("Opus: encoding failed: {}", opus_strerror(bytes));
      return false;
    }
    packets.emplace_back(buffer.begin(), buffer.begin() + bytes);
    encoded_samples += kFrameSamples;
    const auto last = offset + kFrameSamples >= padded.size();
    if (packets.size() == kPacketsPerPage || last) {
      // The last page's granule position marks where the real audio ends,
      // which trims the padding on decode.
      const auto granule = last ? end_granule : encoded_samples * kGranuleScale;
      writer.WritePage(packets, granule, last ? kLastPage : 0);
      packets.clear();
    }
  }
  if (!stream) {
    Log("Opus: writing {} failed", path.string());
    return false;
  }
  return true;
}

}  // namespace sotto
