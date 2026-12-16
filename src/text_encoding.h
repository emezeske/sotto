#pragma once

#include <string>

namespace sotto {

// Text is UTF-8 inside Sotto and UTF-16 at the Win32 boundary. Invalid input
// gives an empty string.
[[nodiscard]] std::wstring Widen(const std::string& utf8);
[[nodiscard]] std::string Narrow(const std::wstring& wide);

}  // namespace sotto
