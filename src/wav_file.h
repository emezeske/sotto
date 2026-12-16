#pragma once

#include <filesystem>
#include <optional>
#include <vector>

namespace sotto {

// Mono samples from a 16 kHz WAV (16-bit PCM or 32-bit float; channels are
// averaged), or nothing, with the reason logged, for anything else.
[[nodiscard]] std::optional<std::vector<float>> ReadWav(
    const std::filesystem::path& path);

// Writes 16 kHz mono 16-bit PCM. False, with the reason logged, on failure.
bool WriteWav(const std::filesystem::path& path,
              const std::vector<float>& samples);

}  // namespace sotto
