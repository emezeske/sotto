#pragma once

#include <filesystem>
#include <span>

namespace sotto {

// Writes 16 kHz mono samples as an Ogg Opus file (RFC 7845) at 32 kbps:
// speech at about an eighth of the size of 16-bit WAV, and still more than
// a speech recognizer needs. False, with the reason logged, on failure.
bool WriteOggOpus(const std::filesystem::path& path,
                  std::span<const float> samples);

}  // namespace sotto
