#include "preview_decoder.h"

#include "log.h"
#include "speech_models.h"

namespace sotto {

PreviewDecoder::PreviewDecoder(const Config& config, ResultCallback on_result)
    : config_(config),
      on_result_(std::move(on_result)),
      thread_([this] { Run(); }) {}

PreviewDecoder::~PreviewDecoder() {
  {
    const auto lock = std::scoped_lock{mutex_};
    stopping_ = true;
  }
  wake_.notify_one();
  thread_.join();
}

bool PreviewDecoder::TrySubmit(uint64_t generation, std::vector<float> audio) {
  {
    const auto lock = std::scoped_lock{mutex_};
    if (busy_ || stopping_) {
      return false;
    }
    busy_ = true;
    job_ = Job{.generation = generation, .audio = std::move(audio)};
  }
  wake_.notify_one();
  return true;
}

bool PreviewDecoder::WaitUntilLoaded(std::chrono::milliseconds timeout) {
  auto lock = std::unique_lock{mutex_};
  wake_.wait_for(lock, timeout,
                 [this] { return loading_ != Loading::kInProgress; });
  return loading_ == Loading::kLoaded;
}

void PreviewDecoder::Run() {
  auto config = config_;
  config.asr_threads = config_.preview_threads;
  // The preview is replaced by the final text, which is biased; speed
  // matters more here.
  config.decoding_method = "greedy_search";
  const auto models = SpeechModels::Load(config);
  {
    const auto lock = std::scoped_lock{mutex_};
    loading_ = models != nullptr ? Loading::kLoaded : Loading::kFailed;
    busy_ = models == nullptr;
  }
  wake_.notify_all();
  if (models == nullptr) {
    // Dictation still works without it; only the grey preview text is lost.
    Log("Preview: loading the models failed; no text is shown until a pause");
    return;
  }
  for (;;) {
    auto job = Job{};
    {
      auto lock = std::unique_lock{mutex_};
      wake_.wait(lock, [this] { return stopping_ || job_.has_value(); });
      if (stopping_) {
        return;
      }
      job = std::move(*job_);
      job_.reset();
    }
    auto text = models->Decode(job.audio.data(), job.audio.size());
    {
      // Idle before the callback, so a resubmission from it is accepted.
      const auto lock = std::scoped_lock{mutex_};
      busy_ = false;
    }
    on_result_(job.generation, std::move(text));
  }
}

}  // namespace sotto
