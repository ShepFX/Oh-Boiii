#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include <game/game.hpp>

#include "gsc/func/func.hpp"

namespace free_run {
namespace {
void do_nothing(game::scr::scriptInstance_t) {}

// Dedicated servers load free_run_times.gsc too. It does nothing there, but a
// match can't start while a script calls a function that doesn't exist
struct server_functions final : server_component {
  DEFINE_COMPONENT_NAME("free_run_server");

  void post_unpack() override {
    for (const char *name : {"FreeRunStarted", "FreeRunStopped", "FreeRunFrame",
                             "FreeRunFinished"}) {
      gsc::register_builtin(game::scr::scriptInstance_t::SCRIPTINSTANCE_SERVER,
                            name, do_nothing);
    }
  }
};
} // namespace
} // namespace free_run

REGISTER_COMPONENT(free_run::server_functions)
