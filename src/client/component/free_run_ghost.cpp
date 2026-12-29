#include <std_include.hpp>

#include "free_run_ghost.hpp"

#include <loader/component_loader.hpp>

#include <game/game.hpp>
#include <game/utils.hpp>

#include <utils/cryptography.hpp>
#include <utils/io.hpp>
#include <utils/string.hpp>

#include "free_run.hpp"
#include "gsc/func/func.hpp"
#include "scheduler.hpp"
#include "toast.hpp"

namespace free_run::ghosts {
namespace {
// The values of boiii_freeRunGhost
enum class rival : int { none, own_best, fastest_player };

// How often the server is asked if someone was faster
constexpr std::chrono::seconds CHECK_INTERVAL = 60s;

game::EngineDependentDvar chosen_rival;

struct race {
  int board{};
  ghost_recorder recorder;
  shared_ghost rival;
  race_clock clock;
  ghost_frame shown{}; // What the client script draws now
};

// The server's scripts record, and the client's draw, on different threads
utils::concurrency::container<race> current;

// Only used on the server's thread
std::array<std::optional<shared_ghost>, BOARD_COUNT> best_runs;

// The fastest run of all players, as far as we know
struct fastest_run {
  bool loaded{};
  shared_ghost ghost;
  std::string hash;
  race_clock::clock::time_point next_check{};
};
utils::concurrency::container<std::array<fastest_run, BOARD_COUNT>>
    fastest_runs;

rival get_rival() { return static_cast<rival>(chosen_rival.get_int()); }

std::filesystem::path get_file(const std::string_view kind, const int board) {
  return game::get_game_path() / "boiii_players" / "user" / "free_run" /
         std::format("{}_{}.ghost", kind, board);
}

std::string read_file(const std::filesystem::path &path) {
  std::string file;
  return utils::io::file_exists(path) && utils::io::read_file(path, &file)
             ? file
             : std::string();
}

shared_ghost read_ghost(const std::string &file, const int board) {
  std::optional<ghost> ghost = unpack_ghost(file);
  if (!ghost || ghost->result.board != board) {
    return nullptr;
  }
  return std::make_shared<const free_run::ghost>(std::move(*ghost));
}

shared_ghost &get_best(const int board) {
  std::optional<shared_ghost> &best = best_runs[board - 1];
  if (!best) {
    best = read_ghost(read_file(get_file("best", board)), board);
  }
  return *best;
}

bool save(const std::filesystem::path &path, const std::string &file) {
  // A crash halfway through mustn't cost the player the old one
  std::filesystem::path part = path;
  part += ".part";
  std::error_code error;
  if (utils::io::write_file(part, file)) {
    std::filesystem::rename(part, path, error);
  } else {
    error = std::make_error_code(std::errc::io_error);
  }
  return !error;
}

void load_fastest(fastest_run &fastest, const int board) {
  if (std::exchange(fastest.loaded, true)) {
    return;
  }
  const std::string file = read_file(get_file("fastest", board));
  fastest.ghost = read_ghost(file, board);
  if (fastest.ghost) {
    fastest.hash = utils::string::to_lower(
        utils::cryptography::sha256::compute(file, true));
  }
}

shared_ghost get_fastest(const int board) {
  return fastest_runs.access<shared_ghost>([&](auto &runs) {
    fastest_run &fastest = runs[board - 1];
    load_fastest(fastest, board);
    return fastest.ghost;
  });
}

// Runs on the slow pipeline
void update_fastest(const int board, const std::string &known_hash) {
  const std::optional<shared_ghost_file> answer =
      free_run::get_ghost(board, known_hash);
  if (!answer || answer->hash == known_hash) {
    return;
  }
  // No ghost at all means that its player was taken off the board
  const shared_ghost ghost = read_ghost(answer->file, board);
  if (!ghost && !answer->hash.empty()) {
    return;
  }
  fastest_runs.access([&](auto &runs) {
    runs[board - 1].ghost = ghost;
    runs[board - 1].hash = answer->hash;
  });
  if (ghost) {
    save(get_file("fastest", board), answer->file);
  } else {
    utils::io::remove_file(get_file("fastest", board));
  }
}

// Asks for a faster ghost now and then, so it is there before the next run
void check_fastest(const int board) {
  if (board == 0 || get_rival() != rival::fastest_player) {
    return;
  }
  fastest_runs.access([&](auto &runs) {
    fastest_run &fastest = runs[board - 1];
    load_fastest(fastest, board);
    const auto now = race_clock::clock::now();
    if (now < fastest.next_check) {
      return;
    }
    fastest.next_check = now + CHECK_INTERVAL;
    scheduler::once(
        [board, hash = fastest.hash] { update_fastest(board, hash); },
        scheduler::pipeline::slow);
  });
}

shared_ghost pick_rival(const int board) {
  const shared_ghost best = get_best(board);
  if (get_rival() != rival::fastest_player) {
    return best;
  }
  const shared_ghost fastest = get_fastest(board);
  // Nobody to race but yourself, if you are the fastest
  return !fastest || (best && best->result.time < fastest->result.time)
             ? best
             : fastest;
}

// FreeRunFrame(<milliseconds since the start>, <origin>, <angles>, <movement>)
void gscr_free_run_frame(const game::scr::scriptInstance_t inst) {
  game::vec3_t origin{};
  game::vec3_t angles{};
  const int32_t time = game::scr::Scr_GetInt(inst, 0);
  game::scr::Scr_GetVector(inst, 1, &origin);
  game::scr::Scr_GetVector(inst, 2, &angles);
  const int move = game::scr::Scr_GetInt(inst, 3);
  const ghost_frame frame{
      .time = time,
      .origin = {origin[0], origin[1], origin[2]},
      .pitch = angles[0],
      .yaw = angles[1],
      .move = move >= 0 && move < static_cast<int>(movement::count)
                  ? static_cast<movement>(move)
                  : movement::stand};
  current.access([&](race &race) {
    race.recorder.add(frame);
    race.clock.follow(time, race_clock::clock::now());
  });
}

// FreeRunStopped(). Also called before the first run
void gscr_free_run_stopped(game::scr::scriptInstance_t) {
  current.access([](race &race) { race = {}; });
  check_fastest(get_board());
}

// <movement> = FreeRunGhostMove(), or -1 if there is no ghost to draw. It also
// decides what the other two return, so all three belong to the same moment
void cscr_free_run_ghost_move(const game::scr::scriptInstance_t inst) {
  const int move = current.access<int>([](race &race) {
    if (!race.rival || get_rival() == rival::none) {
      return -1;
    }
    const std::optional<ghost_frame> frame =
        get_ghost_frame(*race.rival, race.clock.get(race_clock::clock::now()));
    if (!frame) {
      return -1;
    }
    race.shown = *frame;
    return static_cast<int>(frame->move);
  });
  game::scr::Scr_AddInt(inst, move);
}

// <origin> = FreeRunGhostOrigin()
void cscr_free_run_ghost_origin(const game::scr::scriptInstance_t inst) {
  const ghost_frame frame =
      current.access<ghost_frame>([](const race &race) { return race.shown; });
  const game::vec3_t origin{frame.origin[0], frame.origin[1], frame.origin[2]};
  game::scr::Scr_AddVector(inst, &origin);
}

// <yaw> = FreeRunGhostYaw()
void cscr_free_run_ghost_yaw(const game::scr::scriptInstance_t inst) {
  game::scr::Scr_AddFloat(inst, current.access<float>([](const race &race) {
    return race.shown.yaw;
  }));
}

struct component final : client_component {
  DEFINE_COMPONENT_NAME("free_run_ghost");

  void post_unpack() override {
    chosen_rival = game::register_dvar_int(
        "boiii_freeRunGhost", static_cast<int>(rival::own_best),
        static_cast<int>(rival::none), static_cast<int>(rival::fastest_player),
        game::dvarFlags_e::ARCHIVE,
        "Free Run ghost: 0 = none, 1 = your best run, 2 = the fastest player");

    using game::scr::scriptInstance_t;
    gsc::register_builtin(scriptInstance_t::SCRIPTINSTANCE_SERVER,
                          "FreeRunFrame", gscr_free_run_frame, 4, 4);
    gsc::register_builtin(scriptInstance_t::SCRIPTINSTANCE_SERVER,
                          "FreeRunStopped", gscr_free_run_stopped, 0, 0);
    gsc::register_builtin(scriptInstance_t::SCRIPTINSTANCE_CLIENT,
                          "FreeRunGhostMove", cscr_free_run_ghost_move, 0, 0);
    gsc::register_builtin(scriptInstance_t::SCRIPTINSTANCE_CLIENT,
                          "FreeRunGhostOrigin", cscr_free_run_ghost_origin, 0,
                          0);
    gsc::register_builtin(scriptInstance_t::SCRIPTINSTANCE_CLIENT,
                          "FreeRunGhostYaw", cscr_free_run_ghost_yaw, 0, 0);
  }
};
} // namespace

void start(const int board) {
  const shared_ghost rival = pick_rival(board);
  current.access([&](race &race) {
    race = {.board = board, .rival = rival};
    race.clock.restart(0, race_clock::clock::now());
  });
}

shared_ghost finish(const run &result) {
  // The ghost runs on to the end of its own run
  std::optional<ghost> ghost =
      current.access<std::optional<free_run::ghost>>([&](race &race) {
        return race.board == result.board ? race.recorder.finish(result)
                                          : std::nullopt;
      });
  shared_ghost &best = get_best(result.board);
  if (!ghost || (best && best->result.time <= result.time)) {
    return nullptr;
  }
  best = std::make_shared<const free_run::ghost>(std::move(*ghost));
  scheduler::once(
      [best = best] {
        if (!save(get_file("best", best->result.board), pack_ghost(*best))) {
          toast::warn("Free Run", "Your best run couldn't be saved.");
        }
      },
      scheduler::pipeline::slow);
  return best;
}
} // namespace free_run::ghosts

REGISTER_COMPONENT(free_run::ghosts::component)
