#include "text_encoding.h"

#include <windows.h>

namespace sotto {

std::wstring Widen(const std::string& utf8) {
  if (utf8.empty()) {
    return {};
  }
  const auto size = static_cast<int>(utf8.size());
  const auto length = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                          utf8.c_str(), size, nullptr, 0);
  if (length <= 0) {
    return {};
  }
  auto wide = std::wstring(length, L'\0');
  MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8.c_str(), size,
                      wide.data(), length);
  return wide;
}

std::string Narrow(const std::wstring& wide) {
  if (wide.empty()) {
    return {};
  }
  const auto size = static_cast<int>(wide.size());
  const auto length =
      WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.c_str(), size,
                          nullptr, 0, nullptr, nullptr);
  if (length <= 0) {
    return {};
  }
  auto utf8 = std::string(length, '\0');
  WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide.c_str(), size,
                      utf8.data(), length, nullptr, nullptr);
  return utf8;
}

}  // namespace sotto
