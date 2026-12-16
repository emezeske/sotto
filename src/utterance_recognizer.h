#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "config.h"
#include "speech_models.h"

namespace sotto {

// Whether a phrase is most likely not speech: Parakeet turns a breath, a
// mouth noise or a keystroke that the VAD let through into a lone filler
// ("Okay.", "Mm.", "Uh"). Only a short last phrase after real ones is judged,
// as a hands-free dictation listens on while the speaker reaches for Enter.
[[nodiscard]] bool IsLikelyNoise(std::string_view text, double seconds);

struct UtteranceResult {
  // With the dictionary's replacements applied, which the caller does.
  std::string text;
  // As the recognizer produced it.
  std::string raw_text;
  std::vector<float> audio;
  int segment_count = 0;
  // From Finish() being called to the text being ready: the latency left
  // after key-up.
  double finish_milliseconds = 0;
};

// Turns one utterance into text. Each VAD segment is decoded as soon as the
// speaker pauses, so when the utterance ends only the last segment is left
// to decode. Synchronous; the caller supplies the thread.
class UtteranceRecognizer {
 public:
  UtteranceRecognizer(const Config& config, const SpeechModels& models);
  ~UtteranceRecognizer() = default;

  UtteranceRecognizer(const UtteranceRecognizer&) = delete;
  UtteranceRecognizer& operator=(const UtteranceRecognizer&) = delete;
  UtteranceRecognizer(UtteranceRecognizer&&) = delete;
  UtteranceRecognizer& operator=(UtteranceRecognizer&&) = delete;

  // Starts an utterance with the audio captured just before it.
  void Begin(std::vector<float> preroll);
  void Append(const float* samples, size_t count);
  UtteranceResult Finish();

  // The text of the segments decoded so far, for showing while the speaker
  // continues. Grows by one segment at each pause.
  [[nodiscard]] std::string TextSoFar() const;
  // VAD segments closed so far, including any that decoded to nothing.
  [[nodiscard]] int SegmentCount() const { return segment_count_; }
  // The audio after the last decoded segment: the phrase still being spoken,
  // with any silence before it.
  [[nodiscard]] std::vector<float> UndecodedAudio() const;
  [[nodiscard]] size_t UndecodedSamples() const {
    return audio_.size() - decoded_until_;
  }
  // Whether the voice detector hears speech now. Parakeet invents words
  // ("Mm-hmm.") for short stretches of near-silence, which a preview of them
  // would show.
  [[nodiscard]] bool InSpeech() const;

 private:
  void FeedVad();
  void DecodeReadySegments();

  const SpeechModels& models_;
  const size_t padding_samples_;
  std::vector<float> audio_;
  size_t vad_fed_samples_ = 0;
  // The end of the audio already decoded, where the preview starts. When the
  // pause between segments is barely longer than the minimum silence, their
  // padding overlaps; a segment starts here instead, so the overlap is not
  // decoded twice.
  size_t decoded_until_ = 0;
  struct DecodedSegment {
    std::string text;
    // The speech the VAD found, without padding.
    double seconds = 0;
  };
  std::vector<DecodedSegment> segments_;
  int segment_count_ = 0;
};

}  // namespace sotto
