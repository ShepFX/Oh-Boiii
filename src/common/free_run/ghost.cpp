#include "ghost.hpp"

#include <algorithm>
#include <cmath>
#include <iterator>
#include <limits>

#include <zlib.h>

namespace free_run {
namespace {
constexpr std::string_view FILE_START = "OBG1";
constexpr size_t MAX_UNPACKED = 4 * 1024 * 1024;
constexpr int32_t MAX_TIME = 6 * 60 * 60 * 1000;
constexpr float POSITION_STEPS = 8.0f; // Per unit, about 3 mm
constexpr float ANGLE_STEPS = 65536.0f / 360.0f;
constexpr int64_t MAX_POSITION = 1 << 20;
// Further than anyone moves between two frames, so the player was put back at
// a checkpoint
constexpr float JUMP_DISTANCE = 250.0f;

class writer {
public:
  void number(uint64_t value) {
    while (value >= 0x80) {
      data_ += static_cast<char>(value | 0x80);
      value >>= 7;
    }
    data_ += static_cast<char>(value);
  }
  void difference(const int64_t value) {
    number((static_cast<uint64_t>(value) << 1) ^
           static_cast<uint64_t>(value >> 63));
  }
  const std::string &data() const { return data_; }

private:
  std::string data_;
};

// Every read after a failed one gives 0, so only the end has to be checked
class reader {
public:
  explicit reader(const std::string_view data) : left_(data) {}

  uint64_t number(const uint64_t max) {
    uint64_t value = 0;
    for (int shift = 0; shift < 64; shift += 7) {
      if (left_.empty()) {
        break;
      }
      const uint8_t byte = static_cast<uint8_t>(left_.front());
      left_.remove_prefix(1);
      value |= static_cast<uint64_t>(byte & 0x7f) << shift;
      if (byte < 0x80) {
        if (value > max) {
          break;
        }
        return failed_ ? 0 : value;
      }
    }
    failed_ = true;
    return 0;
  }
  int64_t difference() {
    const uint64_t value = number(std::numeric_limits<uint32_t>::max());
    return static_cast<int64_t>(value >> 1) ^ -static_cast<int64_t>(value & 1);
  }
  void fail() { failed_ = true; }
  bool failed() const { return failed_; }
  bool done() const { return !failed_ && left_.empty(); }

private:
  std::string_view left_;
  bool failed_{};
};

int64_t to_steps(const float value, const float steps) {
  return std::llround(value * steps);
}

int64_t to_angle(const float degrees) {
  return to_steps(degrees, ANGLE_STEPS) & 0xffff;
}

// The short way round, -32768 to 32767
int64_t turn(const int64_t from, const int64_t to) {
  return static_cast<int16_t>(static_cast<uint16_t>(to - from));
}

float from_angle(const int64_t angle) {
  return static_cast<float>(static_cast<int16_t>(angle)) / ANGLE_STEPS;
}

// Positions are written as the difference from going straight on at the same
// speed, which is nearly always tiny
template <typename Frames, typename F>
void for_each_axis(Frames &frames, const F &visit) {
  for (size_t axis = 0; axis < 3; ++axis) {
    int64_t last = 0;
    int64_t speed = 0;
    for (auto &frame : frames) {
      const int64_t now = visit(frame.origin[axis], last + speed);
      speed = now - last;
      last = now;
    }
  }
}

float distance(const ghost_frame &a, const ghost_frame &b) {
  return std::hypot(a.origin[0] - b.origin[0], a.origin[1] - b.origin[1],
                    a.origin[2] - b.origin[2]);
}

float mix_angles(const float from, const float to, const float share) {
  return from + std::remainder(to - from, 360.0f) * share;
}
} // namespace

std::string pack_ghost(const ghost &ghost) {
  writer out;
  out.number(ghost.result.board);
  out.number(ghost.result.time);
  out.number(ghost.result.faults);
  out.number(ghost.result.retries);
  out.number(ghost.result.bullets);

  out.number(ghost.frames.size());
  int32_t last_time = 0;
  for (const ghost_frame &frame : ghost.frames) {
    out.number(frame.time - last_time);
    last_time = frame.time;
  }
  for_each_axis(ghost.frames, [&](const float value, const int64_t expected) {
    const int64_t now = to_steps(value, POSITION_STEPS);
    out.difference(now - expected);
    return now;
  });
  for (const auto angle : {&ghost_frame::pitch, &ghost_frame::yaw}) {
    int64_t last = 0;
    for (const ghost_frame &frame : ghost.frames) {
      const int64_t now = to_angle(frame.*angle);
      out.difference(turn(last, now));
      last = now;
    }
  }

  for (const ghost_frame &frame : ghost.frames) {
    out.number(static_cast<uint64_t>(frame.move));
  }

  uLongf size = compressBound(static_cast<uLong>(out.data().size()));
  std::string file(size, '\0');
  if (compress2(reinterpret_cast<Bytef *>(file.data()), &size,
                reinterpret_cast<const Bytef *>(out.data().data()),
                static_cast<uLong>(out.data().size()),
                Z_BEST_COMPRESSION) != Z_OK) {
    return {};
  }
  file.resize(size);
  return std::string(FILE_START) + file;
}

std::optional<ghost> unpack_ghost(std::string_view file) {
  if (!file.starts_with(FILE_START) || file.size() > MAX_GHOST_FILE) {
    return std::nullopt;
  }
  file.remove_prefix(FILE_START.size());
  std::string data(MAX_UNPACKED, '\0');
  uLongf size = static_cast<uLongf>(data.size());
  if (uncompress(reinterpret_cast<Bytef *>(data.data()), &size,
                 reinterpret_cast<const Bytef *>(file.data()),
                 static_cast<uLong>(file.size())) != Z_OK) {
    return std::nullopt;
  }

  reader in(std::string_view(data).substr(0, size));
  ghost ghost{};
  constexpr uint64_t MAX_COUNT = 10'000;
  ghost.result.board = static_cast<int>(in.number(BOARD_COUNT));
  ghost.result.time = static_cast<int64_t>(in.number(MAX_TIME));
  ghost.result.faults = static_cast<int>(in.number(MAX_COUNT));
  ghost.result.retries = static_cast<int>(in.number(MAX_COUNT));
  ghost.result.bullets = static_cast<int>(in.number(MAX_COUNT));

  ghost.frames.resize(in.number(MAX_GHOST_FRAMES));
  int64_t last_time = 0;
  for (size_t i = 0; i < ghost.frames.size(); ++i) {
    const int64_t step = static_cast<int64_t>(in.number(MAX_TIME));
    last_time += step;
    if ((i > 0 && step == 0) || last_time > MAX_TIME) {
      in.fail();
    }
    if (in.failed()) {
      return std::nullopt;
    }
    ghost.frames[i].time = static_cast<int32_t>(last_time);
  }
  for_each_axis(ghost.frames, [&](float &value, const int64_t expected) {
    const int64_t now = expected + in.difference();
    if (now < -MAX_POSITION || now > MAX_POSITION) {
      in.fail();
      return int64_t{};
    }
    value = static_cast<float>(now) / POSITION_STEPS;
    return now;
  });
  for (const auto angle : {&ghost_frame::pitch, &ghost_frame::yaw}) {
    int64_t last = 0;
    for (ghost_frame &frame : ghost.frames) {
      last = (last + in.difference()) & 0xffff;
      frame.*angle = from_angle(last);
    }
  }

  for (ghost_frame &frame : ghost.frames) {
    frame.move = static_cast<movement>(
        in.number(static_cast<uint64_t>(movement::count) - 1));
  }

  if (!in.done() || ghost.result.board == 0 || ghost.result.time == 0 ||
      ghost.frames.empty()) {
    return std::nullopt;
  }
  return ghost;
}

std::optional<ghost_frame> get_ghost_frame(const ghost &ghost,
                                           const int32_t time) {
  const auto next =
      std::ranges::upper_bound(ghost.frames, time, {}, &ghost_frame::time);
  if (next == ghost.frames.begin()) {
    return ghost.frames.empty() ? std::nullopt
                                : std::optional(ghost.frames.front());
  }
  const ghost_frame &from = *std::prev(next);
  if (next == ghost.frames.end()) {
    return from.time == time ? std::optional(from) : std::nullopt;
  }
  if (distance(from, *next) > JUMP_DISTANCE) {
    return from;
  }
  const float share = static_cast<float>(time - from.time) /
                      static_cast<float>(next->time - from.time);
  ghost_frame result{.time = time, .move = from.move};
  for (size_t axis = 0; axis < 3; ++axis) {
    result.origin[axis] =
        std::lerp(from.origin[axis], next->origin[axis], share);
  }
  result.pitch = mix_angles(from.pitch, next->pitch, share);
  result.yaw = mix_angles(from.yaw, next->yaw, share);
  return result;
}

void ghost_recorder::add(const ghost_frame &frame) {
  if (frame.time < 0 ||
      (!ghost_.frames.empty() && frame.time <= ghost_.frames.back().time)) {
    return;
  }
  if (ghost_.frames.size() >= MAX_GHOST_FRAMES || frame.time > MAX_TIME) {
    too_long_ = true;
    return;
  }
  ghost_.frames.push_back(frame);
}

std::optional<ghost> ghost_recorder::finish(const run &result) {
  ghost ghost = std::move(ghost_);
  const bool complete = !too_long_ && !ghost.frames.empty();
  restart();
  ghost.result = result;
  return complete ? std::optional(std::move(ghost)) : std::nullopt;
}

namespace {
double to_milliseconds(const race_clock::clock::time_point time) {
  return std::chrono::duration<double, std::milli>(time.time_since_epoch())
      .count();
}
} // namespace

void race_clock::restart(const int32_t run_time, const clock::time_point now) {
  offset_ = run_time - to_milliseconds(now);
}

void race_clock::follow(const int32_t run_time, const clock::time_point now) {
  // A pause or a hitch, which can't be smoothed out
  constexpr double LARGEST_DRIFT = 150.0;
  constexpr double CORRECTION = 0.1;
  const double drift = run_time - to_milliseconds(now) - offset_;
  offset_ += std::abs(drift) > LARGEST_DRIFT ? drift : drift * CORRECTION;
}

int32_t race_clock::get(const clock::time_point now) const {
  return static_cast<int32_t>(std::max(to_milliseconds(now) + offset_, 0.0));
}
} // namespace free_run
