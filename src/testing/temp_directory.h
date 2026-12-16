#pragma once

#include <filesystem>

namespace sotto::testing {

// A fresh directory under the system temp folder, removed with everything in
// it on scope exit. Fails the current test if it cannot be removed: nothing
// else would ever sweep it.
class ScopedTempDirectory {
 public:
  ScopedTempDirectory();
  ~ScopedTempDirectory();

  ScopedTempDirectory(const ScopedTempDirectory&) = delete;
  ScopedTempDirectory& operator=(const ScopedTempDirectory&) = delete;
  ScopedTempDirectory(ScopedTempDirectory&&) = delete;
  ScopedTempDirectory& operator=(ScopedTempDirectory&&) = delete;

  [[nodiscard]] const std::filesystem::path& path() const { return path_; }

 private:
  std::filesystem::path path_;
};

}  // namespace sotto::testing
