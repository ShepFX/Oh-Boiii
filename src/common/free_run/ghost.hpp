#pragma once

#include <array>
#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "scores.hpp"

// A whole Free Run, kept so it can be raced against later
namespace free_run {
// Far more than any run needs, so a damaged or made-up file stays small
constexpr size_t MAX_GHOST_FRAMES = 40'000;
constexpr size_t MAX_GHOST_FILE = 256 * 1024;

// How the runner moves, which decides the animation. Files hold these numbers,
// so new ones go at the end
enum class movement : uint8_t {
  stand,
  run,
  run_back,
  run_left,
  run_right,
  sprint,
  crouch,
  crouch_walk,
  slide,
  jump,
  fall,
  double_jump,
  wall_run_left,
  wall_run_right,
  mantle,
  swim,
  swim_forward,
  ladder,
  count
};

struct ghost_frame {
  int32_t time{}; // Milliseconds since the run began
  std::array<float, 3> origin{};
  float pitch{};
  float yaw{};
  movement move{};
};

struct ghost {
  run result{};
  std::vector<ghost_frame> frames;
};

std::string pack_ghost(const ghost &ghost);
// Nothing if it isn't a whole and sensible run
std::optional<ghost> unpack_ghost(std::string_view file);

// Where the runner is at a time, or nothing once the run is over
std::optional<ghost_frame> get_ghost_frame(const ghost &ghost, int32_t time);

// Builds a ghost while the player runs
class ghost_recorder {
public:
  void restart() { *this = {}; }
  void add(const ghost_frame &frame);
  // Nothing if the run was too long to keep, or nothing was recorded
  std::optional<ghost> finish(const run &result);

private:
  ghost ghost_{};
  bool too_long_{};
};

// The run's clock only moves at each frame of the server, 20 times a second.
// This one follows it smoothly for the frames in between
class race_clock {
public:
  using clock = std::chrono::steady_clock;

  void restart(int32_t run_time, clock::time_point now);
  void follow(int32_t run_time, clock::time_point now);
  int32_t get(clock::time_point now) const;

private:
  double offset_{}; // From the real clock to the run's, in milliseconds
};
} // namespace free_run
