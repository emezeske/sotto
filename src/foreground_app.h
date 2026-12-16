#pragma once

#include <string>

namespace sotto {

// The executable name of the focused window's process without ".exe", for
// example "Code", or empty if it cannot be read (an elevated process).
[[nodiscard]] std::string ForegroundAppName();

}  // namespace sotto
