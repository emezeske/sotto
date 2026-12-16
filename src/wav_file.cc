#include "wav_file.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iterator>

#include "config.h"
#include "log.h"

namespace sotto {

namespace {

constexpr auto kFormatPcm = uint16_t{1};
constexpr auto kFormatFloat = uint16_t{3};
constexpr auto kFormatExtensible = uint16_t{0xFFFE};

template <typename T>
T ReadLittleEndian(const char* bytes) {
  T value;
  std::memcpy(&value, bytes, sizeof(T));
  return value;
}

template <typename T>
void WriteLittleEndian(std::ofstream& stream, T value) {
  stream.write(reinterpret_cast<const char*>(&value), sizeof(T));
}

struct WavLayout {
  uint16_t format = 0;
  uint16_t channels = 0;
  uint32_t sample_rate = 0;
  uint16_t bits_per_sample = 0;
  const char* data = nullptr;
  size_t data_size = 0;
};

WavLayout ParseChunks(const std::vector<char>& bytes) {
  auto layout = WavLayout{};
  auto offset = size_t{12};
  while (offset + 8 <= bytes.size()) {
    const char* chunk = bytes.data() + offset;
    const auto chunk_size = std::min<size_t>(
        ReadLittleEndian<uint32_t>(chunk + 4), bytes.size() - offset - 8);
    if (std::memcmp(chunk, "fmt ", 4) == 0 && chunk_size >= 16) {
      layout.format = ReadLittleEndian<uint16_t>(chunk + 8);
      layout.channels = ReadLittleEndian<uint16_t>(chunk + 10);
      layout.sample_rate = ReadLittleEndian<uint32_t>(chunk + 12);
      layout.bits_per_sample = ReadLittleEndian<uint16_t>(chunk + 22);
      // WAVE_FORMAT_EXTENSIBLE keeps the real format in its subformat GUID,
      // whose first two bytes are the classic format tag.
      if (layout.format == kFormatExtensible && chunk_size >= 26) {
        layout.format = ReadLittleEndian<uint16_t>(chunk + 32);
      }
    } else if (std::memcmp(chunk, "data", 4) == 0) {
      layout.data = chunk + 8;
      layout.data_size = chunk_size;
    }
    // Chunks are padded to an even size.
    offset += 8 + chunk_size + (chunk_size & 1U);
  }
  return layout;
}

}  // namespace

std::optional<std::vector<float>> ReadWav(const std::filesystem::path& path) {
  auto stream = std::ifstream{path, std::ios::binary};
  if (!stream) {
    Log("WAV: cannot open {}", path.string());
    return std::nullopt;
  }
  const auto bytes = std::vector<char>(std::istreambuf_iterator<char>{stream},
                                       std::istreambuf_iterator<char>{});
  if (bytes.size() < 12 || std::memcmp(bytes.data(), "RIFF", 4) != 0 ||
      std::memcmp(bytes.data() + 8, "WAVE", 4) != 0) {
    Log("WAV: {} is not a RIFF/WAVE file", path.string());
    return std::nullopt;
  }

  const auto layout = ParseChunks(bytes);
  const auto is_pcm16 =
      layout.format == kFormatPcm && layout.bits_per_sample == 16;
  const auto is_float32 =
      layout.format == kFormatFloat && layout.bits_per_sample == 32;
  if (layout.data == nullptr || layout.channels == 0 ||
      layout.sample_rate != kSampleRate || !(is_pcm16 || is_float32)) {
    Log("WAV: {} must be 16 kHz, 16-bit PCM or 32-bit float (format {}, {} "
        "Hz, {} bits)",
        path.string(), layout.format, layout.sample_rate,
        layout.bits_per_sample);
    return std::nullopt;
  }

  const auto bytes_per_sample = size_t{layout.bits_per_sample} / 8;
  const auto frame_count =
      layout.data_size / (bytes_per_sample * layout.channels);
  auto samples = std::vector<float>(frame_count);
  for (auto frame = size_t{0}; frame < frame_count; ++frame) {
    auto sum = 0.0F;
    for (auto channel = size_t{0}; channel < layout.channels; ++channel) {
      const char* sample = layout.data + ((frame * layout.channels) + channel) *
                                             bytes_per_sample;
      sum += is_pcm16 ? static_cast<float>(ReadLittleEndian<int16_t>(sample)) /
                            32768.0F
                      : ReadLittleEndian<float>(sample);
    }
    samples[frame] = sum / static_cast<float>(layout.channels);
  }
  return samples;
}

bool WriteWav(const std::filesystem::path& path,
              const std::vector<float>& samples) {
  auto stream = std::ofstream{path, std::ios::binary};
  if (!stream) {
    Log("WAV: cannot create {}", path.string());
    return false;
  }
  const auto data_size =
      static_cast<uint32_t>(samples.size() * sizeof(int16_t));
  stream.write("RIFF", 4);
  WriteLittleEndian<uint32_t>(stream, 36 + data_size);
  stream.write("WAVEfmt ", 8);
  WriteLittleEndian<uint32_t>(stream, 16);
  WriteLittleEndian<uint16_t>(stream, kFormatPcm);
  WriteLittleEndian<uint16_t>(stream, 1);
  WriteLittleEndian<uint32_t>(stream, kSampleRate);
  WriteLittleEndian<uint32_t>(stream, kSampleRate * sizeof(int16_t));
  WriteLittleEndian<uint16_t>(stream, sizeof(int16_t));
  WriteLittleEndian<uint16_t>(stream, 16);
  stream.write("data", 4);
  WriteLittleEndian<uint32_t>(stream, data_size);
  for (const auto sample : samples) {
    const auto clamped = std::clamp(sample, -1.0F, 1.0F);
    WriteLittleEndian<int16_t>(
        stream, static_cast<int16_t>(std::lround(clamped * 32767.0F)));
  }
  if (!stream) {
    Log("WAV: writing {} failed", path.string());
    return false;
  }
  return true;
}

}  // namespace sotto
