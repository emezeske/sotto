#include "config.h"

#include <shlobj.h>

#include <array>
#include <system_error>

#include "log.h"

namespace sotto {

namespace {

std::filesystem::path LocalAppDataDirectory() {
  PWSTR path = nullptr;
  const auto result =
      SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &path);
  if (FAILED(result)) {
    CoTaskMemFree(path);
    Log("Config: finding %LOCALAPPDATA% failed ({}); using the temp directory",
        HresultString(result));
    return std::filesystem::temp_directory_path();
  }
  auto directory = std::filesystem::path{path};
  CoTaskMemFree(path);
  return directory;
}

}  // namespace

Config LoadConfig() {
  auto config = Config{};
  config.models_directory = SOTTO_MODELS_DIR;
  auto models_override = std::array<wchar_t, MAX_PATH>{};
  const auto override_length = GetEnvironmentVariableW(
      L"SOTTO_MODELS_DIR", models_override.data(), MAX_PATH);
  if (override_length > 0 && override_length < MAX_PATH) {
    config.models_directory = models_override.data();
  }
  config.data_directory = LocalAppDataDirectory() / "Sotto";
  // Personal, like the rest of the data directory, so never in the repo.
  config.dictionary_file = config.data_directory / "dictionary.txt";
  auto error = std::error_code{};
  std::filesystem::create_directories(config.data_directory, error);
  if (error) {
    Log("Config: creating {} failed: {}", config.data_directory.string(),
        error.message());
  }
  return config;
}

}  // namespace sotto
