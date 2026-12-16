#include "speech_models.h"

#include <algorithm>
#include <array>
#include <chrono>
#include <fstream>
#include <iterator>
#include <sstream>
#include <string_view>
#include <system_error>
#include <unordered_map>
#include <vector>

#include "dictionary.h"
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

std::string ReadFile(const std::filesystem::path& path) {
  auto stream = std::ifstream{path, std::ios::binary};
  return {std::istreambuf_iterator<char>{stream},
          std::istreambuf_iterator<char>{}};
}

// Each word piece's id, without the special tokens.
std::unordered_map<std::string, int> PieceIds(std::string_view tokens_text) {
  auto ids = std::unordered_map<std::string, int>{};
  auto lines = std::istringstream{std::string{tokens_text}};
  auto line = std::string{};
  while (std::getline(lines, line)) {
    const auto space = line.rfind(' ');
    if (space == std::string::npos || line.starts_with('<')) {
      continue;
    }
    ids.emplace(line.substr(0, space), std::stoi(line.substr(space + 1)));
  }
  return ids;
}

// SentencePiece BPE: the word-start mark and each character start as
// pieces, and the adjacent pair whose join has the lowest id (the earliest
// merge) joins, until no join is a piece. Empty if a character has no piece.
std::vector<std::string> SplitWord(
    std::string_view word, const std::unordered_map<std::string, int>& ids) {
  auto pieces = std::vector<std::string>{"\xe2\x96\x81"};
  for (const auto c : word) {
    const auto continues_character =
        (static_cast<unsigned char>(c) & 0xC0U) == 0x80U;
    if (continues_character && pieces.size() > 1) {
      pieces.back() += c;
    } else {
      pieces.emplace_back(1, c);
    }
  }
  while (true) {
    auto best = pieces.size();
    auto best_id = 0;
    for (auto index = size_t{0}; index + 1 < pieces.size(); ++index) {
      const auto found = ids.find(pieces[index] + pieces[index + 1]);
      if (found != ids.end() &&
          (best == pieces.size() || found->second < best_id)) {
        best = index;
        best_id = found->second;
      }
    }
    if (best == pieces.size()) {
      break;
    }
    pieces[best] += pieces[best + 1];
    pieces.erase(pieces.begin() + static_cast<std::ptrdiff_t>(best) + 1);
  }
  const auto spellable = std::ranges::all_of(
      pieces, [&ids](const std::string& piece) { return ids.contains(piece); });
  return spellable ? pieces : std::vector<std::string>{};
}

// sherpa-onnx reads hotwords only from a file, once, while creating the
// recognizer. A file of this process's own keeps two processes (Sotto,
// sotto-transcribe, the tests) from reading each other's hotwords.
std::filesystem::path WriteTemporaryFile(const std::string& text) {
  auto directory = std::array<wchar_t, MAX_PATH + 1>{};
  const auto length =
      GetTempPathW(static_cast<DWORD>(directory.size()), directory.data());
  if (length == 0 || length > directory.size()) {
    Log("Models: finding the temp directory failed ({})", GetLastError());
    return {};
  }
  auto file = std::array<wchar_t, MAX_PATH>{};
  if (GetTempFileNameW(directory.data(), L"sot", 0, file.data()) == 0) {
    Log("Models: creating a temp file failed ({})", GetLastError());
    return {};
  }
  auto path = std::filesystem::path{file.data()};
  auto stream = std::ofstream{path, std::ios::binary};
  stream << text;
  stream.close();
  if (!stream) {
    Log("Models: writing {} failed", path.string());
    auto error = std::error_code{};
    std::filesystem::remove(path, error);
    return {};
  }
  return path;
}

}  // namespace

Hotwords MakeHotwords(const std::vector<std::string>& terms,
                      std::string_view tokens_text) {
  const auto ids = PieceIds(tokens_text);
  auto hotwords = Hotwords{};
  for (const auto& term : terms) {
    auto line = std::string{};
    auto words = std::istringstream{term};
    auto word = std::string{};
    auto spellable = term.find(':') == std::string::npos;
    while (spellable && words >> word) {
      const auto pieces = SplitWord(word, ids);
      spellable = !pieces.empty();
      for (const auto& piece : pieces) {
        line += line.empty() ? piece : " " + piece;
      }
    }
    if (spellable && !line.empty()) {
      hotwords.text += line + "\n";
    } else {
      hotwords.left_out.push_back(term);
    }
  }
  return hotwords;
}

std::unique_ptr<SpeechModels> SpeechModels::Load(const Config& config) {
  const auto start = std::chrono::steady_clock::now();
  const auto parakeet = config.asr_model_directory.empty()
                            ? config.models_directory / kParakeetDirectory
                            : config.asr_model_directory;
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
  recognizer_config.decoding_method = config.decoding_method.c_str();
  recognizer_config.max_active_paths = config.max_active_paths;
  auto hotwords = Hotwords{};
  const auto biased = config.decoding_method == "modified_beam_search" &&
                      !config.dictionary_file.empty();
  if (biased) {
    hotwords = MakeHotwords(Dictionary::Load(config.dictionary_file).Terms(),
                            ReadFile(tokens));
  }
  if (!hotwords.left_out.empty()) {
    auto names = std::string{};
    for (const auto& term : hotwords.left_out) {
      names += names.empty() ? term : ", " + term;
    }
    Log("Models: no hotword for {}: the model has no word piece for a "
        "character in it, or it holds a \":\"",
        names);
  }
  const auto hotwords_file = hotwords.text.empty()
                                 ? std::filesystem::path{}
                                 : WriteTemporaryFile(hotwords.text);
  if (!hotwords.text.empty() && hotwords_file.empty()) {
    Log("Models: decoding without hotwords");
    hotwords = Hotwords{};
  }
  // Lines that are all word pieces from tokens.txt are used as they are,
  // which needs no modeling_unit or SentencePiece vocabulary.
  const auto hotwords_file_string = hotwords_file.string();
  if (!hotwords_file.empty()) {
    recognizer_config.hotwords_file = hotwords_file_string.c_str();
    recognizer_config.hotwords_score = config.hotwords_score;
  }
  models->recognizer_ = SherpaOnnxCreateOfflineRecognizer(&recognizer_config);
  if (!hotwords_file.empty()) {
    auto error = std::error_code{};
    std::filesystem::remove(hotwords_file, error);
    if (error) {
      Log("Models: removing {} failed: {}", hotwords_file_string,
          error.message());
    }
  }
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
      "{}, {} threads, {}, {} hotwords)",
      Milliseconds(loaded - start).count(),
      Milliseconds(warmed - loaded).count(), SherpaOnnxGetVersionStr(),
      config.asr_provider, config.asr_threads, config.decoding_method,
      std::ranges::count(hotwords.text, '\n'));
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
