#include "log.h"

#include <windows.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <mutex>

namespace sotto {

namespace {

std::mutex log_mutex;
FILE* log_file = nullptr;
bool echo_log_to_stderr = false;

}  // namespace

void InitLog(const std::filesystem::path& file, bool echo_to_stderr) {
  const auto lock = std::scoped_lock{log_mutex};
  log_file = _wfsopen(file.c_str(), L"a", _SH_DENYNO);
  echo_log_to_stderr = echo_to_stderr;
  if (log_file == nullptr) {
    OutputDebugStringW(L"Sotto: opening the log file failed\n");
  }
}

void LogLine(std::string_view message) {
  const auto now = std::chrono::floor<std::chrono::milliseconds>(
      std::chrono::current_zone()->to_local(std::chrono::system_clock::now()));
  const auto line = std::format("{:%Y-%m-%d %H:%M:%S} {}\n", now, message);

  const auto lock = std::scoped_lock{log_mutex};
  OutputDebugStringA(line.c_str());
  if (log_file != nullptr) {
    fputs(line.c_str(), log_file);
    fflush(log_file);
  }
  if (echo_log_to_stderr) {
    fputs(line.c_str(), stderr);
  }
}

std::string HresultString(int32_t result) {
  return std::format("0x{:08x}", static_cast<uint32_t>(result));
}

}  // namespace sotto
