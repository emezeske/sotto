#pragma once

#include <memory>
#include <string>

#include "config.h"

struct SherpaOnnxOfflineRecognizer;
struct SherpaOnnxVoiceActivityDetector;

namespace sotto {

// Silero VAD consumes audio in windows of exactly this many samples.
constexpr auto kVadWindowSamples = 512;

// The loaded ASR and VAD models. Not thread-safe: one thread uses it at a
// time, and the VAD keeps state between calls.
class SpeechModels {
 public:
  // Null if a model is missing or fails to load; the reason is logged.
  [[nodiscard]] static std::unique_ptr<SpeechModels> Load(const Config& config);
  ~SpeechModels();

  SpeechModels(const SpeechModels&) = delete;
  SpeechModels& operator=(const SpeechModels&) = delete;
  SpeechModels(SpeechModels&&) = delete;
  SpeechModels& operator=(SpeechModels&&) = delete;

  // The text of one complete utterance, trimmed.
  [[nodiscard]] std::string Decode(const float* samples, size_t count) const;
  [[nodiscard]] const SherpaOnnxVoiceActivityDetector* Vad() const {
    return vad_;
  }

 private:
  SpeechModels() = default;

  const SherpaOnnxOfflineRecognizer* recognizer_ = nullptr;
  const SherpaOnnxVoiceActivityDetector* vad_ = nullptr;
};

}  // namespace sotto
