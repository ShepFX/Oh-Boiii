#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <mutex>
#include <optional>

namespace low_latency {
// Works out how long the game can wait before it reads the input for its next
// frame. Without that wait, a frame is finished early and then sits in a queue
// until the graphics card or the screen is ready for it, with input that gets
// older all the while.
//
// The wait grows until frames are ready only just in time, so the graphics card
// always has work and the frame rate stays about the same. It goes back to none
// when the processor is what limits the frame rate, as nothing queues up then.
class pacer {
public:
  using clock = std::chrono::steady_clock;
  using time_point = clock::time_point;
  using duration = std::chrono::duration<double, std::milli>;

  // Around the call that shows a frame. Frames are numbered from 1 in the order
  // they're shown.
  uint64_t present_started(time_point now, bool vsync);
  void present_finished(time_point now);
  // The graphics card has finished every frame up to and including this one
  void gpu_finished(uint64_t frame, time_point now);

  duration wait(time_point now) const;
  void reset();

private:
  // Showing a frame takes a moment even when nothing holds it up. The shortest
  // time seen is taken for that, unless it's longer than this.
  static constexpr duration MAX_PRESENT_COST{2.0};

  struct frame_times {
    uint64_t frame{};
    time_point present_start{};
    bool vsync{};
    std::optional<duration> present_time;
    std::optional<time_point> gpu_end;
    bool counted{};
  };

  frame_times *find(uint64_t frame);
  void count(uint64_t frame);

  mutable std::mutex mutex_;
  std::array<frame_times, 16> frames_{};
  uint64_t last_frame_{};
  uint64_t last_gpu_frame_{};
  duration frame_time_{};
  duration last_error_{};
  duration present_cost_{MAX_PRESENT_COST};
  duration wait_{};
};
} // namespace low_latency
