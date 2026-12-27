#include <std_include.hpp>

#include "func.hpp"

#include <game/impl/scr/scr.hpp>
#include <game/utils.hpp>

#include <component/sv.hpp>
#include <loader/component_loader.hpp>

#include <utils/string.hpp>

using namespace game;
using namespace game::scr;

namespace gsc {
namespace func {
namespace game_log {
namespace {
// Bots all share this range, and only the last byte tells them apart
constexpr XUID BOT_XUID_MASK = 0xFFFFFFFFFFFFFF00;

const game::sv::client_s *get_client(scriptInstance_t inst,
                                     const scr_entref_t *entref) {
  const game::sv::client_s *client =
      entref->classnum == 0
          ? ::sv::get_client(static_cast<game::ClientNum_t>(entref->u.entnum))
          : nullptr;
  if (!client) {
    Scr_ObjectError(inst, "This can only be called on a player");
  }
  return client;
}

// player GetLogGuid();
// The same ID that the status command prints, so that admin tools can match a
// log line to a player. Tools tell bots apart by the "bot" in front
void gscr_get_log_guid(scriptInstance_t inst, scr_entref_t *entref) {
  const game::sv::client_s *client = get_client(inst, entref);
  if (!client) {
    return;
  }

  const XUID xuid = client->get_xuid();
  const bool is_bot = (xuid & BOT_XUID_MASK) == BOT_XUID_MASK;
  Scr_AddString(inst, is_bot ? utils::string::va("bot%d", entref->u.entnum)
                             : utils::string::va("%llx", xuid));
}

// player GetLogName();
// The name that the status command prints. self.name has the clan tag in front
// and is cut short to make room for it
void gscr_get_log_name(scriptInstance_t inst, scr_entref_t *entref) {
  const game::sv::client_s *client = get_client(inst, entref);
  if (!client) {
    return;
  }

  // A semicolon would end the field early
  std::string name = client->name;
  std::erase(name, ';');
  Scr_AddString(inst, name.c_str());
}
} // namespace

struct component final : generic_component {
  DEFINE_COMPONENT_NAME("gsc/func/game_log");

  void post_unpack() override {
    register_builtin(SCRIPTINSTANCE_SERVER, "getlogguid", gscr_get_log_guid, 0);
    register_builtin(SCRIPTINSTANCE_SERVER, "getlogname", gscr_get_log_name, 0);
  }
};
} // namespace game_log
} // namespace func
} // namespace gsc

REGISTER_COMPONENT(gsc::func::game_log::component)
