#include <std_include.hpp>

#include <loader/component_loader.hpp>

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
  }
};
} // namespace dedicated::campaign

REGISTER_COMPONENT(dedicated::campaign::component)
