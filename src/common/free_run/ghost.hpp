#pragma once

#include <array>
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
constexpr size_t MAX_GHOST_ANIMATIONS = 512;
constexpr size_t MAX_GHOST_CHANGES = 40'000;
constexpr size_t MAX_GHOST_FILE = 512 * 1024;

struct ghost_frame {
  int32_t time{}; // Milliseconds since the run began
  std::array<float, 3> origin{};
  float pitch{};
  float yaw{};
};

enum class body_part : uint8_t { legs, torso, count };

// The player's body started another animation
struct ghost_change {
  int32_t time{};
  body_part part{};
  uint16_t animation{}; // In ghost::animations
};

struct ghost {
  run result{};
  std::vector<ghost_frame> frames;
  std::vector<std::string> animations;
  std::vector<ghost_change> changes;
};

std::string pack_ghost(const ghost &ghost);
// Nothing if it isn't a whole and sensible run
std::optional<ghost> unpack_ghost(std::string_view file);

// Where the runner is at a time, or nothing once the run is over
std::optional<ghost_frame> get_ghost_frame(const ghost &ghost, int32_t time);
// The last change of a body part up to a time
const ghost_change *get_ghost_change(const ghost &ghost, body_part part,
                                     int32_t time);

// Builds a ghost while the player runs
class ghost_recorder {
public:
  void restart() { *this = {}; }
  void add_frame(const ghost_frame &frame);
  void add_animation(int32_t time, body_part part, const std::string &name);
  // Nothing if the run was too long to keep, or nothing was recorded
  std::optional<ghost> finish(const run &result);

private:
  ghost ghost_{};
  bool too_long_{};
};
} // namespace free_run
