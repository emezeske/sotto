#include "testing/temp_directory.h"

#include <gtest/gtest.h>

#include <format>
#include <random>
#include <system_error>

namespace sotto::testing {

ScopedTempDirectory::ScopedTempDirectory() {
  auto random = std::random_device{};
  path_ = std::filesystem::temp_directory_path() /
          std::format("sotto-test-{:08x}{:08x}", random(), random());
  auto error = std::error_code{};
  std::filesystem::create_directories(path_, error);
  EXPECT_FALSE(error) << "creating " << path_ << ": " << error.message();
}

ScopedTempDirectory::~ScopedTempDirectory() {
  auto error = std::error_code{};
  std::filesystem::remove_all(path_, error);
  EXPECT_FALSE(error) << "removing " << path_ << ": " << error.message();
}

}  // namespace sotto::testing
