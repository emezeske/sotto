#pragma once

#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "config.h"

namespace sotto {

// Decodes the phrase still being spoken, again and again, for display only.
// It has its own copy of the models on its own thread, so the transcriber,
// which produces the text that is pasted, never waits for it.
class PreviewDecoder {
 public:
  // Runs on the preview thread with the generation of the audio decoded.
  using ResultCallback =
      std::function<void(uint64_t generation, std::string text)>;

  PreviewDecoder(const Config& config, ResultCallback on_result);
  ~PreviewDecoder();

  PreviewDecoder(const PreviewDecoder&) = delete;
  PreviewDecoder& operator=(const PreviewDecoder&) = delete;
  PreviewDecoder(PreviewDecoder&&) = delete;
  PreviewDecoder& operator=(PreviewDecoder&&) = delete;

  // Starts decoding audio unless a decode is already running or the models
  // are not loaded yet; returns whether it started. Callers submit again
  // when a result arrives, so the preview keeps up without queueing.
  bool TrySubmit(uint64_t generation, std::vector<float> audio);

  // Waits for the models to finish loading, for at most timeout; whether
  // they loaded.
  [[nodiscard]] bool WaitUntilLoaded(std::chrono::milliseconds timeout);

 private:
  enum class Loading { kInProgress, kLoaded, kFailed };

  struct Job {
    uint64_t generation = 0;
    std::vector<float> audio;
  };

  void Run();

  const Config config_;
  const ResultCallback on_result_;

  std::mutex mutex_;
  std::condition_variable wake_;
  std::optional<Job> job_;
  Loading loading_ = Loading::kInProgress;
  // True while loading and while decoding.
  bool busy_ = true;
  bool stopping_ = false;

  // Declared last: members are destroyed in reverse order, and the thread
  // uses every member above until the destructor has joined it.
  std::thread thread_;
};

}  // namespace sotto
