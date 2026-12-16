#include "utterance_recognizer.h"

#include <algorithm>
#include <chrono>
#include <cstdint>

#include "sherpa-onnx/c-api/c-api.h"

namespace sotto {

UtteranceRecognizer::UtteranceRecognizer(const Config& config,
                                         const SpeechModels& models)
    : models_(models),
      padding_samples_(static_cast<size_t>(config.segment_padding_milliseconds *
                                           kSampleRate / 1000)) {}

void UtteranceRecognizer::Begin(std::vector<float> preroll) {
  // Segment starts count from the last reset, so after this they index
  // audio_ directly. DecodeReadySegments depends on that. A cancelled
  // utterance can leave segments queued; they are dropped here.
  SherpaOnnxVoiceActivityDetectorReset(models_.Vad());
  SherpaOnnxVoiceActivityDetectorClear(models_.Vad());
  audio_ = std::move(preroll);
  vad_fed_samples_ = 0;
  decoded_until_ = 0;
  segment_texts_.clear();
  segment_count_ = 0;
  FeedVad();
}

void UtteranceRecognizer::Append(const float* samples, size_t count) {
  audio_.insert(audio_.end(), samples, samples + count);
  FeedVad();
}

UtteranceResult UtteranceRecognizer::Finish() {
  const auto start = std::chrono::steady_clock::now();
  const auto remaining = audio_.size() - vad_fed_samples_;
  if (remaining > 0) {
    auto last_window = std::vector<float>(kVadWindowSamples, 0.0F);
    std::copy_n(audio_.begin() + static_cast<ptrdiff_t>(vad_fed_samples_),
                remaining, last_window.begin());
    SherpaOnnxVoiceActivityDetectorAcceptWaveform(
        models_.Vad(), last_window.data(), kVadWindowSamples);
    vad_fed_samples_ = audio_.size();
  }
  SherpaOnnxVoiceActivityDetectorFlush(models_.Vad());
  DecodeReadySegments();
  // Audio the VAD found no speech in is not decoded at all: Parakeet makes
  // words of room noise ("Okay.", "Mm-hmm."), and on Wispr Flow recordings
  // with no segment that was 19 invented texts to 5 real single words.

  auto result = UtteranceResult{};
  result.raw_text = TextSoFar();
  result.text = result.raw_text;
  result.audio = std::move(audio_);
  result.segment_count = segment_count_;
  result.finish_milliseconds = std::chrono::duration<double, std::milli>(
                                   std::chrono::steady_clock::now() - start)
                                   .count();
  audio_.clear();
  decoded_until_ = 0;
  return result;
}

std::vector<float> UtteranceRecognizer::UndecodedAudio() const {
  return {audio_.begin() + static_cast<ptrdiff_t>(decoded_until_),
          audio_.end()};
}

bool UtteranceRecognizer::InSpeech() const {
  return SherpaOnnxVoiceActivityDetectorDetected(models_.Vad()) != 0;
}

std::string UtteranceRecognizer::TextSoFar() const {
  auto text = std::string{};
  for (const auto& segment_text : segment_texts_) {
    if (!text.empty()) {
      text += ' ';
    }
    text += segment_text;
  }
  return text;
}

void UtteranceRecognizer::FeedVad() {
  while (audio_.size() - vad_fed_samples_ >= kVadWindowSamples) {
    SherpaOnnxVoiceActivityDetectorAcceptWaveform(
        models_.Vad(), audio_.data() + vad_fed_samples_, kVadWindowSamples);
    vad_fed_samples_ += kVadWindowSamples;
    DecodeReadySegments();
  }
}

void UtteranceRecognizer::DecodeReadySegments() {
  const auto* vad = models_.Vad();
  while (SherpaOnnxVoiceActivityDetectorEmpty(vad) == 0) {
    const auto* segment = SherpaOnnxVoiceActivityDetectorFront(vad);
    if (segment == nullptr) {
      break;
    }
    // The segment is sliced out of audio_ with padding rather than taken as
    // is: Silero's boundaries clip soft onsets and tails.
    const auto audio_size = static_cast<int64_t>(audio_.size());
    const auto padding = static_cast<int64_t>(padding_samples_);
    const auto begin =
        std::clamp<int64_t>(segment->start - padding,
                            static_cast<int64_t>(decoded_until_), audio_size);
    const auto end = std::clamp<int64_t>(segment->start + segment->n + padding,
                                         0, audio_size);
    SherpaOnnxDestroySpeechSegment(segment);
    SherpaOnnxVoiceActivityDetectorPop(vad);
    ++segment_count_;
    if (end <= begin) {
      continue;
    }
    decoded_until_ = static_cast<size_t>(end);
    auto text =
        models_.Decode(audio_.data() + begin, static_cast<size_t>(end - begin));
    if (!text.empty()) {
      segment_texts_.push_back(std::move(text));
    }
  }
}

}  // namespace sotto
