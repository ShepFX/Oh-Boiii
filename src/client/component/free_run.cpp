#include <std_include.hpp>

#include "free_run.hpp"
#include "free_run_ghost.hpp"

#include <loader/component_loader.hpp>

#include <game/game.hpp>
#include <game/impl/ugc/ugc.hpp>
#include <game/utils.hpp>

#include <utils/string.hpp>

#include "auth.hpp"
#include "gsc/func/func.hpp"
#include "name.hpp"
#include "scheduler.hpp"
#include "script.hpp"
#include "server_list.hpp"
#include "toast.hpp"

namespace free_run {
namespace {
using clock = std::chrono::steady_clock;

struct course {
  std::string_view map;
  const char *name;
};

constexpr course COURSES[BOARD_COUNT] = {
    {"mp_freerun_01", "Alpha"},
    {"mp_freerun_02", "Sidewinder"},
    {"mp_freerun_03", "Infected"},
    {"mp_freerun_04", "Blackout"},
};

// How long a server that didn't answer is left alone, so menus don't wait for
// it over and over
constexpr std::chrono::seconds UNREACHABLE_PAUSE = 20s;
// Ghosts can wait, and a list server may not have them at all
constexpr std::chrono::seconds GHOST_UNREACHABLE_PAUSE = 10min;
constexpr int TICKET_ATTEMPTS = 3;
// Waits between tries to send a time
constexpr std::chrono::seconds SUBMIT_DELAYS[] = {5s, 20s, 60s};

// Our own socket, because the game's is only read while the game's main thread
// isn't waiting for anything
class connection {
public:
  bool exchange(const std::string &packet, const client::receiver &receive,
                const std::chrono::milliseconds timeout) {
    if (!open()) {
      return false;
    }
    if (sendto(socket_, packet.data(), static_cast<int>(packet.size()), 0,
               reinterpret_cast<const sockaddr *>(&server_),
               sizeof(server_)) == SOCKET_ERROR) {
      return false;
    }

    const clock::time_point end = clock::now() + timeout;
    char buffer[2048];
    while (true) {
      const int64_t left =
          std::chrono::duration_cast<std::chrono::milliseconds>(end -
                                                                clock::now())
              .count();
      if (left <= 0) {
        return false;
      }
      fd_set sockets{};
      FD_SET(socket_, &sockets);
      const timeval wait{.tv_usec = static_cast<long>(left) * 1000};
      if (select(0, &sockets, nullptr, nullptr, &wait) <= 0) {
        return false;
      }
      sockaddr_in sender{};
      int sender_size = sizeof(sender);
      const int size =
          recvfrom(socket_, buffer, sizeof(buffer), 0,
                   reinterpret_cast<sockaddr *>(&sender), &sender_size);
      if (size > 0 && sender.sin_addr.s_addr == server_.sin_addr.s_addr &&
          sender.sin_port == server_.sin_port &&
          receive({buffer, static_cast<size_t>(size)})) {
        return true;
      }
    }
  }

  // True if it's a different server from before
  bool set_server(const game::net::netadr_t &address) {
    sockaddr_in server{};
    server.sin_family = AF_INET;
    server.sin_port = htons(address.port);
    server.sin_addr.s_addr = address.addr;
    const bool changed = server.sin_port != server_.sin_port ||
                         server.sin_addr.s_addr != server_.sin_addr.s_addr;
    server_ = server;
    return changed;
  }

private:
  SOCKET socket_{INVALID_SOCKET};
  sockaddr_in server_{};

  bool open() {
    if (socket_ == INVALID_SOCKET) {
      socket_ = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    }
    return socket_ != INVALID_SOCKET;
  }
};

struct server_access {
  connection link;
  client talk{[this](const std::string &packet, const client::receiver &receive,
                     const std::chrono::milliseconds timeout) {
    return link.exchange(packet, receive, timeout);
  }};
  clock::time_point unreachable_until{};
};

utils::concurrency::container<server_access> server;
// Ghosts take a while, which the leaderboard menus mustn't wait for
utils::concurrency::container<server_access> ghost_server;
utils::concurrency::container<std::unordered_set<uint64_t>> row_ids;

template <typename T, typename F>
std::optional<T>
ask_server(const F &question, const bool ignore_pause,
           utils::concurrency::container<server_access> &from = server,
           const std::chrono::seconds pause = UNREACHABLE_PAUSE) {
  return from.access<std::optional<T>>(
      [&](server_access &access) -> std::optional<T> {
        const std::vector<game::net::netadr_t> lists =
            server_list::get_private_masters();
        if (lists.empty() ||
            (!ignore_pause && clock::now() < access.unreachable_until)) {
          return std::nullopt;
        }
        if (access.link.set_server(lists.front())) {
          access.talk.forget_server();
        }
        std::optional<T> answer = question(access.talk);
        access.unreachable_until =
            answer ? clock::time_point{} : clock::now() + pause;
        return answer;
      });
}

// Settings that change how the player moves, or how fast the game runs. This
// client lets players change most of them without cheats
constexpr const char *FIXED_SETTINGS[] = {"timescale",
                                          "com_timescale",
                                          "g_speed",
                                          "bg_gravity",
                                          "player_sustainAmmo",
                                          "t7o_strafe_speed_scale",
                                          "t7o_omnimovement",
                                          "t7o_perk_fastads_multiplier"};

bool is_at_default(const char *name) {
  const game::EngineDependentDvarMut found = game::get_dvar(name);
  if (!found) {
    return true;
  }
  auto *dvar = found.resolve().cl;
  switch (dvar->type()) {
  case game::dvarType_t::BOOL:
    return dvar->current().enabled() == dvar->reset().enabled();
  case game::dvarType_t::INT:
    return dvar->current().integer() == dvar->reset().integer();
  default:
    return std::abs(dvar->current().value() - dvar->reset().value()) < 0.001f;
  }
}

// Why times don't count right now, or nothing if they do
std::optional<std::string> find_unfair_setting() {
  if (game::cheats() || (*game::sv_cheats && game::sv_cheats->get_bool())) {
    return "cheats are on";
  }
  if (game::ugc::active_mod->publisherId[0] != 0) {
    return "a mod is loaded";
  }
  if (!script::uses_only_bundled_scripts()) {
    return "custom scripts are loaded";
  }
  for (const char *name : FIXED_SETTINGS) {
    if (!is_at_default(name)) {
      return utils::string::va("%s was changed", name);
    }
  }
  return std::nullopt;
}

struct attempt {
  int board{};
  std::optional<std::string> unfair; // Why it doesn't count
  bool sent{};                       // Meant for the leaderboard
};

game::EngineDependentDvar send_times;

// Only used on the server's thread
std::optional<attempt> current_attempt;

struct attempt_ticket {
  uint64_t number{};
  std::string ticket;
};

// Written when the server answers
utils::concurrency::container<attempt_ticket> current_ticket;

void check_settings() {
  if (current_attempt && !current_attempt->unfair) {
    current_attempt->unfair = find_unfair_setting();
  }
}

void request_ticket(const uint64_t number, const int board) {
  const uint64_t player_id = auth::get_client_key().get_hash();
  for (int i = 0; i < TICKET_ATTEMPTS && send_times.get_bool(); ++i) {
    const std::optional<std::string> ticket = ask_server<std::string>(
        [&](client &client) { return client.get_ticket(board, player_id); },
        true);
    const bool done = current_ticket.access<bool>([&](attempt_ticket &current) {
      // The player may have started again already
      if (ticket && current.number == number) {
        current.ticket = *ticket;
      }
      return ticket || current.number != number;
    });
    if (done) {
      return;
    }
  }
}

void show_result(const submission &result, const int board) {
  const char *course = COURSES[board - 1].name;
  if (!result.accepted) {
    printf("[Free Run] Time refused: %s\n", result.refusal.c_str());
    toast::warn("Free Run leaderboard", "The leaderboard refused this time.");
  } else if (result.improved) {
    toast::success("Free Run leaderboard",
                   utils::string::va("New best. You're number %d on %s.",
                                     result.rank, course));
  }
}

void share_ghost(const run &run, const ghosts::shared_ghost &ghost) {
  ask_server<bool>(
      [&](client &client) {
        return client.send_ghost(run.board, run.time, pack_ghost(*ghost),
                                 auth::get_client_key())
                   ? std::optional(true)
                   : std::nullopt;
      },
      false, ghost_server, GHOST_UNREACHABLE_PAUSE);
}

void submit_run(const run &run, const std::string &ticket,
                const ghosts::shared_ghost &ghost, const size_t tries) {
  if (!send_times.get_bool()) {
    return;
  }
  const std::optional<submission> result = ask_server<submission>(
      [&](client &client) {
        return client.submit(run, ticket, name::get_player_name(),
                             auth::get_client_key());
      },
      true);
  if (result) {
    show_result(*result, run.board);
    if (result->improved && ghost) {
      share_ghost(run, ghost);
    }
  } else if (tries < std::size(SUBMIT_DELAYS)) {
    scheduler::once([run, ticket, ghost,
                     tries] { submit_run(run, ticket, ghost, tries + 1); },
                    scheduler::pipeline::slow, SUBMIT_DELAYS[tries]);
  } else {
    toast::warn("Free Run leaderboard",
                "Your time wasn't sent, the leaderboard can't be reached.");
  }
}

// FreeRunStarted()
void gscr_free_run_started(game::scr::scriptInstance_t) {
  static uint64_t last_number = 0;
  const uint64_t number = ++last_number;
  current_ticket.access(
      [&](attempt_ticket &current) { current = {.number = number}; });
  current_attempt.reset();

  const int board = get_board();
  if (board == 0) {
    return;
  }
  current_attempt = attempt{.board = board,
                            .unfair = find_unfair_setting(),
                            .sent = send_times.get_bool()};
  ghosts::start(board);
  if (current_attempt->sent && !current_attempt->unfair) {
    scheduler::once([number, board] { request_ticket(number, board); },
                    scheduler::pipeline::slow);
  }
}

// FreeRunFinished(<time>, <faults>, <retries>, <bullet penalties>)
void gscr_free_run_finished(const game::scr::scriptInstance_t inst) {
  check_settings();
  const std::optional<attempt> finished =
      std::exchange(current_attempt, std::nullopt);
  if (!finished) {
    return;
  }
  const run run{.board = finished->board,
                .time = game::scr::Scr_GetInt(inst, 0),
                .faults = game::scr::Scr_GetInt(inst, 1),
                .retries = game::scr::Scr_GetInt(inst, 2),
                .bullets = game::scr::Scr_GetInt(inst, 3)};
  const ghosts::shared_ghost ghost =
      finished->unfair ? nullptr : ghosts::finish(run);
  if (!finished->sent || !send_times.get_bool()) {
    return;
  }
  if (finished->unfair) {
    toast::info("Free Run leaderboard",
                "This time doesn't count: " + *finished->unfair + ".");
    return;
  }
  const std::string ticket = current_ticket.copy().ticket;
  if (ticket.empty()) {
    toast::warn("Free Run leaderboard",
                "This time doesn't count: the leaderboard couldn't be reached "
                "when the run began.");
    return;
  }
  scheduler::once([run, ticket, ghost] { submit_run(run, ticket, ghost, 0); },
                  scheduler::pipeline::slow);
}

struct component final : client_component {
  DEFINE_COMPONENT_NAME("free_run");

  void post_unpack() override {
    send_times = game::register_dvar_bool(
        "boiii_freeRunLeaderboard", true, game::dvarFlags_e::ARCHIVE,
        "Send your Free Run times to the public leaderboards");

    using game::scr::scriptInstance_t;
    gsc::register_builtin(scriptInstance_t::SCRIPTINSTANCE_SERVER,
                          "FreeRunStarted", gscr_free_run_started, 0, 0);
    gsc::register_builtin(scriptInstance_t::SCRIPTINSTANCE_SERVER,
                          "FreeRunFinished", gscr_free_run_finished, 4, 4);
    // A setting could be changed during a run and put back before the end
    scheduler::loop(check_settings, scheduler::pipeline::server, 100ms);
  }
};
} // namespace

int get_board() {
  if (game::gametype().value_or("") != "fr") {
    return 0;
  }
  const std::string_view map = game::get_mapname().value_or("");
  const auto found = std::ranges::find(COURSES, map, &course::map);
  return found == std::end(COURSES)
             ? 0
             : static_cast<int>(found - std::begin(COURSES)) + 1;
}

std::optional<page> get_top(const int board, const int first_rank,
                            const size_t count) {
  return ask_server<page>(
      [&](client &client) { return client.get_top(board, first_rank, count); },
      false);
}

std::optional<page> get_players(const int board,
                                const std::vector<uint64_t> &ids) {
  return ask_server<page>(
      [&](client &client) { return client.get_players(board, ids); }, false);
}

std::optional<shared_ghost_file> get_ghost(const int board,
                                           const std::string &known_hash) {
  return ask_server<shared_ghost_file>(
      [&](client &client) { return client.get_ghost(board, known_hash); },
      false, ghost_server, GHOST_UNREACHABLE_PAUSE);
}

uint64_t get_row_id(const std::string &player,
                    const std::vector<uint64_t> &known_ids) {
  for (const uint64_t id : known_ids) {
    if (get_player_key(id) == player) {
      return id;
    }
  }
  const uint64_t id = strtoull(player.c_str(), nullptr, 16);
  row_ids.access([id](std::unordered_set<uint64_t> &ids) { ids.insert(id); });
  return id;
}

bool is_row_id(const uint64_t id) {
  return row_ids.access<bool>([id](const std::unordered_set<uint64_t> &ids) {
    return ids.contains(id);
  });
}
} // namespace free_run

REGISTER_COMPONENT(free_run::component)
