#pragma once

#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "dictionary.h"
#include "preview_decoder.h"
#include "speech_models.h"
#include "utterance_recognizer.h"

namespace sotto {

// Owns the speech models on a worker thread. Audio and commands go through
// one queue, so a Begin or End always lands at the right point in the audio.
class Transcriber {
 public:
  // All run on the worker thread.
  struct Callbacks {
    // Once, after loading the models.
    std::function<void(bool loaded)> on_ready;
    // While an utterance is spoken: final_text is its decoded segments,
    // which change only at pauses; provisional_text is the latest preview of
    // the phrase still being spoken, which may change as it continues.
    std::function<void(uint64_t utterance_id,
                       std::string final_text,
                       std::string provisional_text)>
        on_partial;
    // At End(), with the utterance's final result.
    std::function<void(uint64_t utterance_id, UtteranceResult result)>
        on_result;
    // At most once an utterance: speech stopped for the hands-free pause
    // (heard_speech), or none came within the no-speech limit.
    std::function<void(uint64_t utterance_id, bool heard_speech)> on_silence;
  };

  // Loads the models on the worker thread.
  Transcriber(const Config& config, Callbacks callbacks);
  ~Transcriber();

  Transcriber(const Transcriber&) = delete;
  Transcriber& operator=(const Transcriber&) = delete;
  Transcriber(Transcriber&&) = delete;
  Transcriber& operator=(Transcriber&&) = delete;

  // Called from the audio thread with every captured block.
  void PushAudio(const float* samples, size_t count);

  void Begin(uint64_t utterance_id);
  // Delivers the utterance's result through on_result.
  void End();
  // Drops the utterance; no result is delivered.
  void Cancel();

 private:
  enum class CommandType { kAudio, kBegin, kEnd, kCancel, kPreview, kStop };
  struct Command {
    CommandType type;
    std::vector<float> samples;
    uint64_t utterance_id = 0;
    // For kPreview: what the preview decoder made of the given generation.
    uint64_t generation = 0;
    std::string text;
  };

  void Enqueue(Command command);
  void Run();
  void Handle(const Command& command);
  void HandleAudio(const std::vector<float>& samples);
  void HandlePreview(uint64_t generation, const std::string& text);
  void TrackSilence(size_t samples);
  void SubmitPreview();
  void KeepPreroll(const std::vector<float>& samples);

  const Config config_;
  const Callbacks callbacks_;
  const size_t preroll_samples_;
  const size_t preview_minimum_samples_;
  const size_t pause_samples_;
  const size_t no_speech_samples_;

  std::mutex mutex_;
  std::condition_variable wake_;
  std::deque<Command> queue_;

  // Its results come back through the queue above, which therefore outlives
  // it.
  PreviewDecoder preview_;

  // Worker-thread state.
  DictionaryFile dictionary_file_;
  // The dictionary as of the current utterance's Begin().
  Dictionary dictionary_;
  std::unique_ptr<SpeechModels> models_;
  std::unique_ptr<UtteranceRecognizer> recognizer_;
  std::deque<float> preroll_;
  bool recording_ = false;
  uint64_t utterance_id_ = 0;
  // Changes whenever the undecoded audio starts somewhere else (a segment
  // was decoded, an utterance began or ended), so a preview of older audio
  // is recognized and dropped.
  uint64_t generation_ = 0;
  uint64_t previewed_generation_ = 0;
  size_t previewed_samples_ = 0;
  // For on_silence, per utterance.
  bool heard_speech_ = false;
  bool silence_reported_ = false;
  size_t recorded_samples_ = 0;
  size_t samples_since_speech_ = 0;

  // Declared last: members are destroyed in reverse order, and the worker
  // uses every member above until the destructor has joined it.
  std::thread thread_;
};

}  // namespace sotto
