#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include "../scheduler.hpp"
#include "command.hpp"
#include "setup_check.hpp"

#include <game/game.hpp>
#include <game/utils.hpp>

#include <utils/flags.hpp>
#include <utils/hook.hpp>

// The dedicated server was only made for Multiplayer, so campaign maps need a
// few things that it leaves out
namespace dedicated::campaign {
namespace {
constexpr int32_t NO_ENTITY = 0x3FF;
// From the game's code, `playerState_s` isn't right this far in
constexpr size_t MELEE_TARGET_OFFSET = 0x99C;
constexpr size_t MELEE_ATTACKER_OFFSET = 0x9C4;

utils::hook::detour spawn_entity_hook;
utils::hook::detour client_connect_hook;
utils::hook::detour sound_exists_hook;
utils::hook::detour map_switch_load_hook;

// From the game's code, `client_s` has no name for it. Set once a client has
// loaded the next map
constexpr size_t PRELOAD_FINISHED_OFFSET = 0xE50E0;

// How long a finished mission waits for players to close its report
constexpr std::chrono::seconds REPORT_TIME = 60s;
// How long the switch then waits for players who are still loading
constexpr std::chrono::seconds LOAD_TIME = 2min;

constexpr std::string_view LAST_MISSION = "cp_mi_zurich_coalescence";
constexpr std::chrono::seconds EMPTY_TIME = 2min;

game::EngineDependentDvar sv_skip_safehouses;

bool is_campaign() {
  return game::com::Com_SessionMode_IsMode(game::eModes::CAMPAIGN);
}

bool is_spawn_point(const std::string_view classname) {
  return classname.starts_with("cp_") &&
         (classname.contains("_spawn") || classname.contains("_respawn") ||
          classname.contains("_intermission"));
}

// Scripts look for spawn points among the script structs. The server only turns
// Multiplayer's into those, so campaign had none and players never spawned.
// Nothing uses the returned entity
game::level::gentity_t *spawn_entity_stub(game::level::SpawnVar *spawn_var,
                                          const uint16_t index) {
  if (is_campaign()) {
    const char *classname = nullptr;
    game::G_SpawnVarString(spawn_var, "classname", "", &classname);
    if (classname && is_spawn_point(classname)) {
      game::G_SpawnVarToScriptStruct(spawn_var);
      game::G_SpawnScriptStruct(spawn_var);
      return nullptr;
    }
  }
  return spawn_entity_hook.invoke<game::level::gentity_t *>(spawn_var, index);
}

// Until a player spawns, their state is all zeros, which says that they are in
// a melee with entity 0. The game only clears that when they spawn
const char *client_connect_stub(const game::ClientNum_t client_num,
                                const uint32_t script_pers_id) {
  const char *refusal =
      client_connect_hook.invoke<const char *>(client_num, script_pers_id);
  if (*game::g_clients) {
    auto *player =
        reinterpret_cast<uint8_t *>(&(*game::g_clients)[+client_num].ps);
    *reinterpret_cast<int32_t *>(player + MELEE_TARGET_OFFSET) = NO_ENTITY;
    *reinterpret_cast<int32_t *>(player + MELEE_ATTACKER_OFFSET) = NO_ENTITY;
  }
  return refusal;
}

// Campaign's scripts ask if a voice line exists before playing it, and wait for
// its end either way. With -nosnd none exist, so the mission would get stuck.
// The server doesn't need them, because players have the sound files
void sound_exists_stub(const game::scr::scriptInstance_t inst,
                       game::scr::scr_entref_t *entref) {
  if (!is_campaign()) {
    sound_exists_hook.invoke<void>(inst, entref);
    return;
  }
  const char *name = game::scr::Scr_GetString(inst, 0);
  game::scr::Scr_AddInt(inst, name && *name ? 1 : 0);
}

// The game's scripts move the server on to the next mission by themselves. In
// between, most of them go to a safehouse, where half the players have to get
// ready first
void map_switch_load_stub(const char *map, const char *gametype,
                          const int32_t lighting, const bool preload_only) {
  // An error while a map loads leaves the switch unfinished, and the game then
  // ignores every later one
  if (game::sv::sv_mapSwitch->state == game::sv::MapSwitchState_t::SWITCHING) {
    game::sv::sv_mapSwitch->state = game::sv::MapSwitchState_t::IDLE;
  }

  std::string next = map ? map : "";
  if (is_campaign()) {
    if (next.starts_with("cp_sh_") && sv_skip_safehouses.get_bool()) {
      const std::string queued(
          game::cp_queued_level->get_string().value_or(""));
      if (!queued.empty()) {
        printf("[Campaign] Skipping %s\n", next.c_str());
        next = queued;
      }
    }

    // The switch would never end without the map
    if (!is_map_installed(next)) {
      printf("[WARNING] The next mission, '%s', is not in the zone folder. "
             "Going back to sv_maprotation.\n",
             next.c_str());
      if (!preload_only) {
        command::trigger_map_rotation();
      }
      return;
    }
    printf("[Campaign] %s %s\n",
           preload_only ? "Preloading" : "Next mission:", next.c_str());
  }
  map_switch_load_hook.invoke<void>(next.c_str(), gametype, lighting,
                                    preload_only);
}

bool &preload_finished(game::sv::client_s &client) {
  return *reinterpret_cast<bool *>(reinterpret_cast<uint8_t *>(&client) +
                                   PRELOAD_FINISHED_OFFSET);
}

bool is_empty() {
  return game::connected_client_count() == game::test_client_count();
}

// The last mission only ends once a player has closed the credits, so it never
// would if everyone left during them
void leave_abandoned_last_mission() {
  using clock = std::chrono::steady_clock;
  static bool had_players = false;
  static clock::time_point last_player{};

  if (!is_campaign() ||
      game::get_dvar_string("mapname").value_or("") != LAST_MISSION) {
    had_players = false;
    return;
  }

  const clock::time_point now = clock::now();
  if (!is_empty()) {
    had_players = true;
    last_player = now;
  } else if (had_players && now - last_player >= EMPTY_TIME) {
    had_players = false;
    printf("[Campaign] Everyone left the last mission, starting over\n");
    command::trigger_map_rotation();
  }
}

// The game has no time limit on either wait, because a host could always end
// them. Here one idle or stuck player would hold up everyone
void limit_map_switch_waits() {
  using clock = std::chrono::steady_clock;
  static std::optional<clock::time_point> waiting_since;
  static std::optional<clock::time_point> requested_since;

  const game::sv::MapSwitch &map_switch = *game::sv::sv_mapSwitch;
  if (!is_campaign() ||
      map_switch.state != game::sv::MapSwitchState_t::WAITING) {
    waiting_since.reset();
    requested_since.reset();
    return;
  }

  const clock::time_point now = clock::now();
  if (!map_switch.switchRequested) {
    requested_since.reset();
    if (map_switch.preloadOnly) {
      waiting_since.reset();
      return;
    }
    if (!waiting_since) {
      waiting_since = now;
    }

    const bool empty = is_empty();
    if (empty || now - *waiting_since >= REPORT_TIME) {
      printf("[Campaign] %s, moving on\n",
             empty ? "Nobody is here" : "The mission's end took too long");
      game::sv::SV_MapSwitch_Switch();
    }
    return;
  }

  if (!requested_since) {
    requested_since = now;
  }
  const bool late = now - *requested_since >= LOAD_TIME;
  game::foreach_connected_client([late](game::sv::client_s &client) {
    // Bots never say that they have loaded
    if ((late || client.bIsTestClient) && !preload_finished(client)) {
      if (!client.bIsTestClient) {
        printf("[Campaign] Not waiting for a player who is still loading\n");
      }
      preload_finished(client) = true;
    }
  });
}
} // namespace

struct component final : server_component {
  DEFINE_COMPONENT_NAME("campaign");

  void post_unpack() override {
    spawn_entity_hook.create(game::G_CallSpawn.get(), spawn_entity_stub);
    client_connect_hook.create(game::ClientConnect.get(), client_connect_stub);
    if (utils::flags::has_flag("nosnd")) {
      sound_exists_hook.create(game::scr::cmd::ScrCmd_SoundExists.get(),
                               sound_exists_stub);
    }

    sv_skip_safehouses = game::register_dvar_bool(
        "sv_skip_safehouses", true, game::dvarFlags_e::NONE,
        "Go straight to the next campaign mission instead of a safehouse");
    map_switch_load_hook.create(game::sv::SV_MapSwitch_Load.get(),
                                map_switch_load_stub);
    scheduler::loop(limit_map_switch_waits, scheduler::pipeline::main, 1s);
    scheduler::loop(leave_abandoned_last_mission, scheduler::pipeline::main,
                    1s);
  }
};
} // namespace dedicated::campaign

REGISTER_COMPONENT(dedicated::campaign::component)
