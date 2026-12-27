#include <std_include.hpp>

#include "func.hpp"

#include <game/impl/scr/scr.hpp>
#include <game/utils.hpp>

#include <component/game_log.hpp>
#include <component/sv.hpp>
#include <loader/component_loader.hpp>

using namespace game;
using namespace game::scr;

namespace gsc {
namespace func {
namespace game_log {
namespace {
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
void gscr_get_log_guid(scriptInstance_t inst, scr_entref_t *entref) {
  if (const game::sv::client_s *client = get_client(inst, entref)) {
    Scr_AddString(inst,
                  ::game_log::get_player_id(
                      *client, static_cast<game::ClientNum_t>(entref->u.entnum))
                      .c_str());
  }
}

// player GetLogName();
void gscr_get_log_name(scriptInstance_t inst, scr_entref_t *entref) {
  if (const game::sv::client_s *client = get_client(inst, entref)) {
    Scr_AddString(inst, ::game_log::get_player_name(*client).c_str());
  }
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
