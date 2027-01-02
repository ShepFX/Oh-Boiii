#pragma once

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace utils {
// Allows each address a steady rate of packets with short bursts. A sender's
// address is easily faked, so this is only for keeping one address from asking
// for too much work, or from having too much sent to it.
class rate_limiter {
public:
  using clock = std::chrono::steady_clock;

  rate_limiter(const double per_second, const double burst,
               const size_t max_tracked = 16384)
      : per_second_(per_second), burst_(burst), max_tracked_(max_tracked) {}

  bool allow(const uint32_t address, const clock::time_point now) {
    const std::scoped_lock lock(this->mutex_);
    auto found = this->buckets_.find(address);
    if (found == this->buckets_.end()) {
      // A flood from made-up addresses mustn't use up all the memory
      if (this->buckets_.size() >= this->max_tracked_) {
        this->buckets_.clear();
      }
      found = this->buckets_.emplace(address, bucket{this->burst_, now}).first;
    }

    bucket &entry = found->second;
    const std::chrono::duration<double> passed = now - entry.updated;
    entry.tokens = std::min(this->burst_,
                            entry.tokens + passed.count() * this->per_second_);
    entry.updated = now;
    if (entry.tokens < 1.0) {
      return false;
    }
    entry.tokens -= 1.0;
    return true;
  }

  bool allow(const uint32_t address) {
    return this->allow(address, clock::now());
  }

private:
  struct bucket {
    double tokens{};
    clock::time_point updated{};
  };

  double per_second_;
  double burst_;
  size_t max_tracked_;
  std::mutex mutex_;
  std::unordered_map<uint32_t, bucket> buckets_;
};
} // namespace utils
