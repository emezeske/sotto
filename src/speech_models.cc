#include "speech_models.h"

#include <chrono>
#include <string_view>
#include <vector>

#include "log.h"
#include "sherpa-onnx/c-api/c-api.h"

namespace sotto {

namespace {

constexpr auto kParakeetDirectory =
    std::string_view{"sherpa-onnx-nemo-parakeet-tdt-0.6b-v2-int8"};
constexpr auto kVadModel = std::string_view{"silero_vad.onnx"};
constexpr auto kVadBufferSeconds = 120.0F;

bool AllExist(const std::vector<std::filesystem::path>& files) {
  auto all_exist = true;
  for (const auto& file : files) {
    if (!std::filesystem::exists(file)) {
      Log("Models: missing {}", file.string());
      all_exist = false;
    }
  }
  return all_exist;
}

std::string Trim(std::string_view text) {
  const auto first = text.find_first_not_of(" \t\r\n");
  if (first == std::string_view::npos) {
    return {};
  }
  const auto last = text.find_last_not_of(" \t\r\n");
  return std::string{text.substr(first, last - first + 1)};
}

}  // namespace

std::unique_ptr<SpeechModels> SpeechModels::Load(const Config& config) {
  const auto start = std::chrono::steady_clock::now();
  const auto parakeet = config.models_directory / kParakeetDirectory;
  const auto encoder = (parakeet / "encoder.int8.onnx").string();
  const auto decoder = (parakeet / "decoder.int8.onnx").string();
  const auto joiner = (parakeet / "joiner.int8.onnx").string();
  const auto tokens = (parakeet / "tokens.txt").string();
  const auto vad_model = (config.models_directory / kVadModel).string();
  if (!AllExist({encoder, decoder, joiner, tokens, vad_model})) {
    Log("Models: run `cmake -P scripts/fetch-models.cmake` from the repo "
        "root");
    return nullptr;
  }

  // The constructor is private, so make_unique cannot reach it.
  auto models = std::unique_ptr<SpeechModels>{new SpeechModels{}};

  auto recognizer_config = SherpaOnnxOfflineRecognizerConfig{};
  recognizer_config.feat_config.sample_rate = kSampleRate;
  recognizer_config.feat_config.feature_dim = 80;
  recognizer_config.model_config.transducer.encoder = encoder.c_str();
  recognizer_config.model_config.transducer.decoder = decoder.c_str();
  recognizer_config.model_config.transducer.joiner = joiner.c_str();
  recognizer_config.model_config.tokens = tokens.c_str();
  recognizer_config.model_config.model_type = "nemo_transducer";
  recognizer_config.model_config.num_threads = config.asr_threads;
  recognizer_config.model_config.provider = config.asr_provider.c_str();
  recognizer_config.decoding_method = "greedy_search";
  models->recognizer_ = SherpaOnnxCreateOfflineRecognizer(&recognizer_config);
  if (models->recognizer_ == nullptr) {
    Log("Models: creating the Parakeet recognizer failed");
    return nullptr;
  }

  auto vad_config = SherpaOnnxVadModelConfig{};
  vad_config.silero_vad.model = vad_model.c_str();
  vad_config.silero_vad.threshold = config.vad_threshold;
  vad_config.silero_vad.min_silence_duration =
      config.vad_minimum_silence_seconds;
  vad_config.silero_vad.min_speech_duration = 0.25F;
  vad_config.silero_vad.window_size = kVadWindowSamples;
  vad_config.silero_vad.max_speech_duration = config.vad_maximum_speech_seconds;
  vad_config.sample_rate = kSampleRate;
  vad_config.num_threads = 1;
  vad_config.provider = "cpu";
  models->vad_ =
      SherpaOnnxCreateVoiceActivityDetector(&vad_config, kVadBufferSeconds);
  if (models->vad_ == nullptr) {
    Log("Models: creating the Silero VAD failed");
    return nullptr;
  }

  // ONNX Runtime does much of its setup on the first run; doing it here
  // keeps it off the first dictation.
  const auto loaded = std::chrono::steady_clock::now();
  const auto warmup = std::vector<float>(kSampleRate, 0.0F);
  static_cast<void>(models->Decode(warmup.data(), warmup.size()));
  const auto warmed = std::chrono::steady_clock::now();
  using Milliseconds = std::chrono::duration<double, std::milli>;
  Log("Models: loaded in {:.0f} ms, warmed up in {:.0f} ms (sherpa-onnx {}, "
      "{}, "
      "{} threads)",
      Milliseconds(loaded - start).count(),
      Milliseconds(warmed - loaded).count(), SherpaOnnxGetVersionStr(),
      config.asr_provider, config.asr_threads);
  return models;
}

SpeechModels::~SpeechModels() {
  if (vad_ != nullptr) {
    SherpaOnnxDestroyVoiceActivityDetector(vad_);
  }
  if (recognizer_ != nullptr) {
    SherpaOnnxDestroyOfflineRecognizer(recognizer_);
  }
}

std::string SpeechModels::Decode(const float* samples, size_t count) const {
  const auto* stream = SherpaOnnxCreateOfflineStream(recognizer_);
  if (stream == nullptr) {
    Log("Models: creating a decoding stream failed");
    return {};
  }
  SherpaOnnxAcceptWaveformOffline(stream, kSampleRate, samples,
                                  static_cast<int32_t>(count));
  SherpaOnnxDecodeOfflineStream(recognizer_, stream);
  const auto* result = SherpaOnnxGetOfflineStreamResult(stream);
  auto text = std::string{};
  if (result != nullptr && result->text != nullptr) {
    text = Trim(result->text);
  }
  if (result != nullptr) {
    SherpaOnnxDestroyOfflineRecognizerResult(result);
  }
  SherpaOnnxDestroyOfflineStream(stream);
  return text;
}

}  // namespace sotto
