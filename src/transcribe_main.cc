#include <windows.h>

#include <cstdio>
#include <cwchar>
#include <filesystem>
#include <string_view>
#include <vector>

#include "config.h"
#include "file_transcription.h"
#include "log.h"

namespace {

constexpr auto kUsage =
    "usage: sotto-transcribe [--vad-min-silence SECONDS] [--no-dictionary] "
    "[--threads N] <file.wav>...\n";

}  // namespace

// The entry point must have external linkage.
// NOLINTNEXTLINE(misc-use-internal-linkage)
int wmain(int argument_count, wchar_t** arguments) {
  SetConsoleOutputCP(CP_UTF8);
  auto config = sotto::LoadConfig();
  auto files = std::vector<std::filesystem::path>{};
  for (auto index = 1; index < argument_count; ++index) {
    const auto argument = std::wstring_view{arguments[index]};
    if (argument == L"--vad-min-silence" && index + 1 < argument_count) {
      const auto* value = arguments[++index];
      wchar_t* end = nullptr;
      config.vad_minimum_silence_seconds = std::wcstof(value, &end);
      if (end == value || *end != L'\0' ||
          !(config.vad_minimum_silence_seconds > 0.0F)) {
        fputs(kUsage, stderr);
        return 2;
      }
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
