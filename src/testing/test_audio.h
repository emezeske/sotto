#pragma once

#include <vector>

#include "config.h"

namespace sotto::testing {

// The defaults, with the repo's models and no data directory: a test never
// writes to the user's %LOCALAPPDATA%\Sotto.
[[nodiscard]] Config TestConfig();

// The sample sentence that ships with the Parakeet model, 7.4 s in three
// phrases: "Well, I don't wish to see it any more, observed Phebe" (0.55 to
// 2.95 s), "turning away her eyes" (3.3 to 4.4 s) and "It is certainly very
// like the old portrait" (5.0 to 7.0 s). Fails the current test if it cannot
// be read.
[[nodiscard]] std::vector<float> SampleSentence();

// Phrases Parakeet reliably transcribes in SampleSentence(), from its first
// and last phrases.
inline constexpr auto kSampleFirstPhrase = "observed Phebe";
inline constexpr auto kSampleSecondPhrase = "the old portrait";

}  // namespace sotto::testing
