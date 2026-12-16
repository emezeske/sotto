#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <optional>
#include <string_view>
#include <vector>

#include "config.h"
#include "file_transcription.h"
#include "log.h"

namespace {

constexpr auto kUsage =
    "usage: sotto-transcribe [--vad-min-silence SECONDS] "
    "[--vad-max-speech SECONDS] [--no-dictionary] [--threads N] "
    "[--greedy] [--hotwords-score SCORE] [--model DIRECTORY] "
    "<file.wav>...\n";

// A positive number, or nothing if the text is not one.
std::optional<float> PositiveNumber(const wchar_t* text) {
  wchar_t* end = nullptr;
  const auto number = std::wcstof(text, &end);
  if (end == text || *end != L'\0' || !(number > 0.0F)) {
    return std::nullopt;
  }
  return number;
}

}  // namespace

// The entry point must have external linkage.
// NOLINTNEXTLINE(misc-use-internal-linkage)
int wmain(int argument_count, wchar_t** arguments) {
  SetConsoleOutputCP(CP_UTF8);
  auto config = sotto::LoadConfig();
  auto files = std::vector<std::filesystem::path>{};
  for (auto index = 1; index < argument_count; ++index) {
    const auto argument = std::wstring_view{arguments[index]};
    const auto is_seconds_option =
        argument == L"--vad-min-silence" || argument == L"--vad-max-speech";
    if (is_seconds_option && index + 1 < argument_count) {
      const auto seconds = PositiveNumber(arguments[++index]);
      if (!seconds.has_value()) {
        fputs(kUsage, stderr);
        return 2;
      }
      auto& setting = argument == L"--vad-min-silence"
                          ? config.vad_minimum_silence_seconds
                          : config.vad_maximum_speech_seconds;
      setting = *seconds;
      continue;
    }
    if (argument == L"--threads" && index + 1 < argument_count) {
      const auto* value = arguments[++index];
      wchar_t* end = nullptr;
      const auto threads = std::wcstol(value, &end, 10);
      if (end == value || *end != L'\0' || threads < 1) {
        fputs(kUsage, stderr);
        return 2;
      }
      config.asr_threads = static_cast<int>(threads);
      continue;
    }
    if (argument == L"--model" && index + 1 < argument_count) {
      config.asr_model_directory = arguments[++index];
      continue;
    }
    if (argument == L"--greedy") {
      config.decoding_method = "greedy_search";
      continue;
    }
    if (argument == L"--hotwords-score" && index + 1 < argument_count) {
      const auto score = PositiveNumber(arguments[++index]);
      if (!score.has_value()) {
        fputs(kUsage, stderr);
        return 2;
      }
      config.hotwords_score = *score;
      continue;
    }
    if (argument == L"--no-dictionary") {
      config.dictionary_file.clear();
      continue;
    }
    if (argument.starts_with(L"--")) {
      fputs(kUsage, stderr);
      return 2;
    }
    files.emplace_back(argument);
  }
  if (files.empty()) {
    fputs(kUsage, stderr);
    return 2;
  }
  sotto::InitLog(config.data_directory / "sotto-transcribe.log", true);
  return sotto::TranscribeFiles(config, files);
}
