#include "login_startup.h"

#include <windows.h>

#include <array>
#include <string>

#include "log.h"

namespace sotto {

namespace {

constexpr auto kRunKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr auto kValueName = L"Sotto";

// The exe's path, quoted for the Run key; empty if it cannot be read.
std::wstring QuotedExecutablePath() {
  auto path = std::array<wchar_t, MAX_PATH>{};
  const auto length =
      GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
  if (length == 0 || length >= path.size()) {
    return {};
  }
  return L"\"" + std::wstring{path.data(), length} + L"\"";
}

}  // namespace

bool StartsAtLogin() {
  auto value = std::array<wchar_t, MAX_PATH + 2>{};
  auto size = static_cast<DWORD>(value.size() * sizeof(wchar_t));
  const auto result = RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValueName,
                                   RRF_RT_REG_SZ, nullptr, value.data(), &size);
  // An entry for an exe somewhere else (another checkout) is not this one.
  return result == ERROR_SUCCESS && value.data() == QuotedExecutablePath();
}

bool SetStartsAtLogin(bool enabled) {
  HKEY key = nullptr;
  auto result =
      RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key);
  if (result != ERROR_SUCCESS) {
    Log("Login startup: opening the Run key failed (error {})", result);
    return false;
  }
  if (enabled) {
    const auto command = QuotedExecutablePath();
    if (command.empty()) {
      RegCloseKey(key);
      Log("Login startup: reading the exe's path failed");
      return false;
    }
    result = RegSetValueExW(
        key, kValueName, 0, REG_SZ,
        reinterpret_cast<const BYTE*>(command.c_str()),
        static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
  } else {
    result = RegDeleteValueW(key, kValueName);
    if (result == ERROR_FILE_NOT_FOUND) {
      result = ERROR_SUCCESS;
    }
  }
  RegCloseKey(key);
  if (result != ERROR_SUCCESS) {
    Log("Login startup: changing the Run key failed (error {})", result);
    return false;
  }
  Log("Login startup: {}", enabled ? "on" : "off");
  return true;
}

}  // namespace sotto
