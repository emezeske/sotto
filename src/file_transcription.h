#pragma once

#include <filesystem>
#include <vector>

#include "config.h"

namespace sotto {

// Runs each file through the same path as live dictation, fed in
// capture-sized blocks, and prints a tab-separated line per file: name,
// duration, segments, the decode time left after the end of the audio, and
// the text. Returns the process exit code.
[[nodiscard]] int TranscribeFiles(
    const Config& config, const std::vector<std::filesystem::path>& files);

}  // namespace sotto
