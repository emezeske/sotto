#include "transcriber.h"

#include "log.h"

namespace sotto {

namespace {

constexpr auto kPreviewLoadTimeout = std::chrono::milliseconds{30000};

}  // namespace

Transcriber::Transcriber(const Config& config, Callbacks callbacks)
    : config_(config),
      callbacks_(std::move(callbacks)),
      preroll_samples_(static_cast<size_t>(config.preroll_milliseconds *
                                           kSampleRate / 1000)),
      preview_minimum_samples_(static_cast<size_t>(
          config.preview_minimum_milliseconds * kSampleRate / 1000)),
      pause_samples_(static_cast<size_t>(config.hands_free_pause_milliseconds *
                                         kSampleRate / 1000)),
      no_speech_samples_(static_cast<size_t>(
          config.hands_free_no_speech_milliseconds * kSampleRate / 1000)),
      preview_(config,
               [this](uint64_t generation, std::string text) {
                 Enqueue({.type = CommandType::kPreview,
                          .generation = generation,
                          .text = std::move(text)});
               }),
      dictionary_file_(config.dictionary_file),
      thread_([this] { Run(); }) {}

Transcriber::~Transcriber() {
  Enqueue({.type = CommandType::kStop});
  thread_.join();
}

void Transcriber::PushAudio(const float* samples, size_t count) {
  Enqueue({.type = CommandType::kAudio,
           .samples = std::vector<float>(samples, samples + count)});
}

void Transcriber::Begin(uint64_t utterance_id) {
  Enqueue({.type = CommandType::kBegin, .utterance_id = utterance_id});
}

void Transcriber::End() { Enqueue({.type = CommandType::kEnd}); }

void Transcriber::Cancel() { Enqueue({.type = CommandType::kCancel}); }

void Transcriber::Enqueue(Command command) {
  {
    const auto lock = std::scoped_lock{mutex_};
    queue_.push_back(std::move(command));
  }
  wake_.notify_one();
}

void Transcriber::Run() {
  models_ = SpeechModels::Load(config_);
  if (models_ != nullptr) {
    recognizer_ = std::make_unique<UtteranceRecognizer>(config_, *models_);
  }
  // The preview loads its own copy in parallel. Ready means both, so the
  // first dictation has its live text; a preview that fails or stalls only
  // costs that text, and its own log line says so.
  if (!preview_.WaitUntilLoaded(kPreviewLoadTimeout)) {
    Log("Preview: not loaded; dictating without live text until it is");
  }
  callbacks_.on_ready(models_ != nullptr);

  for (;;) {
    auto command = Command{};
    {
      auto lock = std::unique_lock{mutex_};
      wake_.wait(lock, [this] { return !queue_.empty(); });
      command = std::move(queue_.front());
      queue_.pop_front();
    }
    if (command.type == CommandType::kStop) {
      return;
    }
    // Without models every command is dropped; the controller shows the
    // failure and never starts an utterance.
    if (recognizer_ != nullptr) {
      Handle(command);
    }
  }
}

void Transcriber::Handle(const Command& command) {
  switch (command.type) {
    case CommandType::kAudio:
      HandleAudio(command.samples);
      return;
    case CommandType::kBegin:
      recording_ = true;
      utterance_id_ = command.utterance_id;
      ++generation_;
      // Once per utterance, so an edited dictionary.txt applies to the next
      // dictation.
      dictionary_ = dictionary_file_.Current();
      heard_speech_ = false;
      silence_reported_ = false;
      recorded_samples_ = 0;
      samples_since_speech_ = 0;
      recognizer_->Begin(std::vector<float>(preroll_.begin(), preroll_.end()));
      preroll_.clear();
      return;
    case CommandType::kEnd:
      if (recording_) {
        recording_ = false;
        ++generation_;
        auto result = recognizer_->Finish();
        result.text = dictionary_.Apply(result.raw_text);
        callbacks_.on_result(utterance_id_, std::move(result));
      }
      return;
    case CommandType::kCancel:
      // No Finish(): it would decode the rest for nothing and hold up the
      // next utterance, and the next Begin() resets the recognizer anyway.
      if (recording_) {
        recording_ = false;
        ++generation_;
      }
      return;
    case CommandType::kPreview:
      HandlePreview(command.generation, command.text);
      return;
    case CommandType::kStop:
      return;
  }
}

void Transcriber::HandleAudio(const std::vector<float>& samples) {
  if (!recording_) {
    KeepPreroll(samples);
    return;
  }
  // Segments rather than texts: one that decoded to nothing still moves the
  // undecoded audio on, so a preview of it is stale too.
  const auto segments_before = recognizer_->SegmentCount();
  recognizer_->Append(samples.data(), samples.size());
  if (recognizer_->SegmentCount() != segments_before) {
    ++generation_;
    callbacks_.on_partial(utterance_id_,
                          dictionary_.Apply(recognizer_->TextSoFar()), {});
  }
  TrackSilence(samples.size());
  SubmitPreview();
}

void Transcriber::TrackSilence(size_t samples) {
  recorded_samples_ += samples;
  if (recognizer_->InSpeech() || recognizer_->SegmentCount() > 0) {
    heard_speech_ = true;
  }
  if (recognizer_->InSpeech()) {
    samples_since_speech_ = 0;
  } else {
    samples_since_speech_ += samples;
  }
  if (silence_reported_) {
    return;
  }
  const auto paused = heard_speech_ && samples_since_speech_ >= pause_samples_;
  const auto never_spoke =
      !heard_speech_ && recorded_samples_ >= no_speech_samples_;
  if (paused || never_spoke) {
    silence_reported_ = true;
    callbacks_.on_silence(utterance_id_, heard_speech_);
  }
}

void Transcriber::HandlePreview(uint64_t generation, const std::string& text) {
  if (!recording_) {
    return;
  }
  // A preview of older audio is not shown, but newer audio may be waiting.
  if (generation == generation_) {
    callbacks_.on_partial(utterance_id_,
                          dictionary_.Apply(recognizer_->TextSoFar()),
                          dictionary_.Apply(text));
  }
  // Right away rather than on the next audio block: the preview runs back
  // to back for as long as there is new audio to show.
  SubmitPreview();
}

void Transcriber::SubmitPreview() {
  const auto undecoded = recognizer_->UndecodedSamples();
  if (undecoded < preview_minimum_samples_ || !recognizer_->InSpeech()) {
    return;
  }
  const auto unchanged =
      generation_ == previewed_generation_ && undecoded == previewed_samples_;
  if (unchanged) {
    return;
  }
  if (preview_.TrySubmit(generation_, recognizer_->UndecodedAudio())) {
    previewed_generation_ = generation_;
    previewed_samples_ = undecoded;
  }
}

void Transcriber::KeepPreroll(const std::vector<float>& samples) {
  preroll_.insert(preroll_.end(), samples.begin(), samples.end());
  if (preroll_.size() > preroll_samples_) {
    preroll_.erase(preroll_.begin(),
                   preroll_.begin() + static_cast<ptrdiff_t>(preroll_.size() -
                                                             preroll_samples_));
  }
}

}  // namespace sotto
