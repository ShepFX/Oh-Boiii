#include <std_include.hpp>

#include "pacer.hpp"

#include <algorithm>

namespace low_latency {
namespace {
using namespace std::chrono_literals;
using duration = pacer::duration;

// How early a frame should be ready, so small changes in the time it takes
// don't leave the graphics card without work
constexpr duration MIN_MARGIN = 1ms;
constexpr double MARGIN_SHARE = 0.1;

// A change shows its effect a few frames later, so bigger steps would
// overshoot. Frames that are held up a bit longer each time need an answer too,
// or the wait would swing up and down.
constexpr double STEP = 0.05;
constexpr double DAMPING = 0.3;

// The longest wait, as a share of the time each frame takes. With VSync, a
// frame that's late by a little has to wait for the screen's next refresh.
constexpr double MAX_WAIT_SHARE = 1.0;
constexpr double MAX_WAIT_SHARE_VSYNC = 0.9;
constexpr duration MAX_WAIT = 50ms;
constexpr duration STALE_AFTER = 250ms;
constexpr double FRAME_TIME_SMOOTHING = 0.1;
} // namespace

uint64_t pacer::present_started(const time_point now, const bool vsync) {
  const std::lock_guard lock(mutex_);
  if (const frame_times *last = this->find(last_frame_)) {
    const duration elapsed = now - last->present_start;
    if (elapsed > STALE_AFTER) {
      frame_time_ = {};
      last_error_ = {};
      wait_ = {};
    } else if (frame_time_ == duration::zero()) {
      frame_time_ = elapsed;
    } else {
      frame_time_ += (elapsed - frame_time_) * FRAME_TIME_SMOOTHING;
    }
  }

  ++last_frame_;
  frames_[last_frame_ % frames_.size()] = {
      .frame = last_frame_, .present_start = now, .vsync = vsync};
  return last_frame_;
}

void pacer::present_finished(const time_point now) {
  const std::lock_guard lock(mutex_);
  if (frame_times *times = this->find(last_frame_)) {
    times->present_time = now - times->present_start;
    this->count(last_frame_);
  }
}

void pacer::gpu_finished(const uint64_t frame, const time_point now) {
  const std::lock_guard lock(mutex_);
  // Old frames can still finish after a reset
  if (frame <= last_gpu_frame_ || frame > last_frame_) {
    return;
  }
  last_gpu_frame_ = frame;
  if (frame_times *times = this->find(frame)) {
    times->gpu_end = now;
    this->count(frame + 1);
  }
}

pacer::duration pacer::wait(const time_point now) const {
  const std::lock_guard lock(mutex_);
  const frame_times &last = frames_[last_frame_ % frames_.size()];
  if (last_frame_ == 0 || last.frame != last_frame_ ||
      now - last.present_start > STALE_AFTER) {
    return {};
  }
  return wait_;
}

// The numbers go on, so a frame from before can't be taken for a new one
void pacer::reset() {
  const std::lock_guard lock(mutex_);
  frames_ = {};
  last_gpu_frame_ = last_frame_;
  frame_time_ = {};
  last_error_ = {};
  present_cost_ = MAX_PRESENT_COST;
  wait_ = {};
}

pacer::frame_times *pacer::find(const uint64_t frame) {
  frame_times &times = frames_[frame % frames_.size()];
  return frame != 0 && times.frame == frame ? &times : nullptr;
}

// Runs once for each frame, as soon as it's known how long the frame was held
// up
void pacer::count(const uint64_t frame) {
  frame_times *times = this->find(frame);
  const frame_times *previous = this->find(frame - 1);
  if (!times || !previous || times->counted || !times->present_time ||
      !previous->gpu_end || frame_time_ == duration::zero()) {
    return;
  }
  times->counted = true;

  const duration margin = std::max(MIN_MARGIN, frame_time_ * MARGIN_SHARE);
  // Below zero if the graphics card had run out of work
  duration held_up = *previous->gpu_end - times->present_start;
  // With VSync, the screen can hold a frame up too
  if (times->vsync) {
    present_cost_ = std::min(present_cost_, *times->present_time);
    held_up = std::max(held_up, *times->present_time - present_cost_);
  }

  const duration error =
      std::clamp(held_up - margin, -frame_time_, frame_time_);
  wait_ += error * STEP + (error - last_error_) * DAMPING;
  last_error_ = error;
  const double share = times->vsync ? MAX_WAIT_SHARE_VSYNC : MAX_WAIT_SHARE;
  wait_ = std::clamp(wait_, duration::zero(),
                     std::min(MAX_WAIT, frame_time_ * share));
}
} // namespace low_latency
