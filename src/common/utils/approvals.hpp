#pragma once

#include <algorithm>
#include <cstdint>
#include <mutex>
#include <set>
#include <string>
#include <string_view>

namespace utils {
enum class approval : uint8_t { unknown, granted, refused };

// Remembers which sources of code the player trusts. Code runs in the name of
// everything that's loaded, so all of it has to be trusted at once.
class approvals {
public:
  using sources = std::set<std::string>;

  approval get(const sources &loaded) const {
    const std::scoped_lock lock(this->mutex_);
    if (!loaded.empty() && std::ranges::includes(this->granted_, loaded)) {
      return approval::granted;
    }
    return this->refused_.contains(loaded) ? approval::refused
                                           : approval::unknown;
  }

  void set(const sources &loaded, const bool granted) {
    const std::scoped_lock lock(this->mutex_);
    if (granted) {
      this->granted_.insert(loaded.begin(), loaded.end());
      this->refused_.erase(loaded);
    } else {
      this->refused_.insert(loaded);
    }
  }

  // For content that is about to change. The folder is given the same way as
  // the sources: lower case, with forward slashes.
  void forget_folder(const std::string_view folder) {
    const auto is_inside = [folder](const std::string &source) {
      return source.starts_with(folder) &&
             (source.size() == folder.size() || source[folder.size()] == '/');
    };
    const std::scoped_lock lock(this->mutex_);
    std::erase_if(this->granted_, is_inside);
    std::erase_if(this->refused_, [&is_inside](const sources &loaded) {
      return std::ranges::any_of(loaded, is_inside);
    });
  }

private:
  mutable std::mutex mutex_;
  sources granted_;
  std::set<sources> refused_;
};
} // namespace utils
