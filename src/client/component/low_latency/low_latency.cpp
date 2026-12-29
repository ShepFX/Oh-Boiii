#include <std_include.hpp>

#include "gpu_clock.hpp"
#include "low_latency.hpp"
#include "pacer.hpp"
#include "wait.hpp"

#include <game/utils.hpp>
#include <loader/component_loader.hpp>

namespace low_latency {
namespace {
game::EngineDependentDvarMut enabled;

// Never freed, because Direct3D and the threads that use these may be gone by
// the time the game exits
pacer &frame_pacer = *new pacer;
gpu_clock &frame_clock = *new gpu_clock(frame_pacer);

std::atomic_bool active{false};
std::atomic_bool stopped{false};

// Loading a map runs through the same frames, and waiting would slow it down
bool in_match() {
  return game::com::Com_IsInGame() &&
         game::cg::clientUIActives->actives[0].connectionState ==
             game::connstate_t::ACTIVE;
}
} // namespace

void before_input() {
  active = !stopped && enabled && enabled.get_bool() && in_match();
  if (active) {
    wait_for(frame_pacer.wait(pacer::clock::now()));
  }
}

void before_present(IDXGISwapChain *swap_chain, const UINT sync_interval,
                    const UINT flags) {
  if (flags & DXGI_PRESENT_TEST) {
    return;
  }
  static bool running = false;
  static bool told = false;
  if (active) {
    running = true;
    if (!frame_clock.before_present(swap_chain, sync_interval != 0) && !told) {
      told = true;
      printf("[Low Input Lag] Not available: this system can't tell when the "
             "graphics card finishes a frame.\n");
    }
  } else if (running) {
    running = false;
    frame_clock.stop();
  }
}

void after_present(const UINT flags) {
  if (active && (flags & DXGI_PRESENT_TEST) == 0) {
    frame_clock.after_present();
  }
}

struct component final : client_component {
  DEFINE_COMPONENT_NAME("low_latency");

  void post_unpack() override {
    enabled = game::register_dvar_bool(
        "boiii_lowLatency", false, game::dvarFlags_e::ARCHIVE,
        "Read the input as late as possible before each frame");
  }

  void pre_destroy() override { stopped = true; }
};
} // namespace low_latency

REGISTER_COMPONENT(low_latency::component)
