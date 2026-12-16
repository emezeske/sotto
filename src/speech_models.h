#pragma once

#include <memory>
#include <string>
#include <string_view>
#include <vector>

#include "config.h"

struct SherpaOnnxOfflineRecognizer;
struct SherpaOnnxVoiceActivityDetector;

namespace sotto {

struct Hotwords {
  // One term per line, as the word pieces the model emits for it, separated
  // by spaces. sherpa-onnx boosts a hypothesis only while its pieces follow
  // a hotword's, so a term split any other way is boosted along a path the
  // model does not take.
  std::string text;
  // Terms with a character no word piece holds, such as "C++", or with a
  // ":", whose piece sherpa-onnx reads as a boost score: one of either would
  // make it drop every hotword.
  std::vector<std::string> left_out;
};
// tokens_text is tokens.txt's "piece id" lines. The model's tokenizer is
// SentencePiece BPE, which the model does not ship, and its ids are in
// merge order, so this splits each word as that tokenizer does.
[[nodiscard]] Hotwords MakeHotwords(const std::vector<std::string>& terms,
                                    std::string_view tokens_text);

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
