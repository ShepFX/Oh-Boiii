#pragma once

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <unordered_map>

namespace utils {
// Slows down password guessing. Each address may be wrong a few times in a row,
// and gets one more try back every now and then.
class guess_limiter {
public:
  using clock = std::chrono::steady_clock;

  static constexpr int32_t MAX_WRONG = 10;
  static constexpr std::chrono::seconds TRY_BACK_AFTER{2};

  bool may_try(const uint32_t address, const clock::time_point now) {
    this->clean_up(now);
    const auto found = this->clear_at_.find(address);
    return found == this->clear_at_.end() ||
           found->second - now <= TRY_BACK_AFTER * (MAX_WRONG - 1);
  }

  void add_wrong(const uint32_t address, const clock::time_point now) {
    clock::time_point &clear_at = this->clear_at_[address];
    clear_at = std::max(clear_at, now) + TRY_BACK_AFTER;
  }

private:
  // When all of the wrong tries are forgotten
  std::unordered_map<uint32_t, clock::time_point> clear_at_;
  clock::time_point next_clean_up_{};

  void clean_up(const clock::time_point now) {
    if (now < this->next_clean_up_) {
      return;
    }
    this->next_clean_up_ = now + std::chrono::seconds(1);
    std::erase_if(this->clear_at_,
                  [now](const auto &entry) { return entry.second <= now; });
  }
};
} // namespace utils
