#include "foreground_app.h"

#include <windows.h>

#include <array>
#include <filesystem>

#include "text_encoding.h"

namespace sotto {

std::string ForegroundAppName() {
  const auto window = GetForegroundWindow();
  if (window == nullptr) {
    return {};
  }
  auto process_id = DWORD{0};
  if (GetWindowThreadProcessId(window, &process_id) == 0) {
    return {};
  }
  const auto process =
      OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, process_id);
  if (process == nullptr) {
    return {};
  }
  auto path = std::array<wchar_t, MAX_PATH>{};
  auto length = static_cast<DWORD>(path.size());
  const auto found =
      QueryFullProcessImageNameW(process, 0, path.data(), &length);
  CloseHandle(process);
  if (found == 0) {
    return {};
  }
  return Narrow(std::filesystem::path{path.data()}.stem().wstring());
}

}  // namespace sotto
