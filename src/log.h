#pragma once

#include <cstdint>
#include <filesystem>
#include <format>
#include <string>
#include <string_view>
#include <utility>

namespace sotto {

// Until this is called, the log only reaches the debugger. Thread-safe.
void InitLog(const std::filesystem::path& file, bool echo_to_stderr);

// Writes a timestamped line to the log file, the debugger, and stderr if
// InitLog asked for it. Thread-safe.
void LogLine(std::string_view message);

template <typename... Arguments>
void Log(std::format_string<Arguments...> format, Arguments&&... arguments) {
  LogLine(std::format(format, std::forward<Arguments>(arguments)...));
}

// An HRESULT as Windows documents it, for example "0x8889000a".
[[nodiscard]] std::string HresultString(int32_t result);

}  // namespace sotto
