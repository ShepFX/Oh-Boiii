#include <std_include.hpp>

#include "fsr.hpp"
#include "report.hpp"
#include "upscaler.hpp"

#include <game/utils.hpp>
#include <loader/component_loader.hpp>

#include <utils/hook.hpp>

namespace fsr {
namespace {
// The order of the options in the graphics settings menu, which also sets the
// game's render resolution to the same percentage
constexpr float RENDER_PERCENT[] = {100.0f, 77.0f, 67.0f, 59.0f, 50.0f};
constexpr float SHARPNESS_STOPS[] = {2.0f, 1.0f, 0.2f};

// A draw that covers the screen is one triangle or one quad
constexpr UINT MAX_FULLSCREEN_VERTICES = 6;
constexpr uint32_t FRAMES_BEFORE_WARNING = 600;

enum context_function : size_t {
  DRAW_INDEXED = 12,
  DRAW = 13,
  DRAW_INDEXED_INSTANCED = 20,
  DRAW_INSTANCED = 21,
  DISPATCH = 41
};
constexpr size_t DEVICE_CREATE_PIXEL_SHADER = 15;
constexpr size_t DEVICE_CREATE_DEFERRED_CONTEXT = 27;

game::EngineDependentDvarMut mode;
game::EngineDependentDvarMut sharpness;

std::mutex upscaler_mutex;
// Never freed, because Direct3D may be gone by the time the game exits
upscaler &scaler = *new upscaler;
std::atomic<UINT> screen_width{0};
std::atomic<UINT> screen_height{0};
std::atomic_bool done_this_frame{false};
std::atomic_bool given_up{false};
// The filters draw through the same hooks
thread_local bool inside_filters = false;

using draw_t = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, UINT, UINT);
using draw_indexed_t = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, UINT,
                                                 UINT, INT);
using dispatch_t = void(STDMETHODCALLTYPE *)(ID3D11DeviceContext *, UINT, UINT,
                                             UINT);

// Deferred contexts have functions of their own on some systems
struct context_hooks {
  utils::hook::detour draw;
  utils::hook::detour draw_indexed;
  utils::hook::detour draw_instanced;
  utils::hook::detour draw_indexed_instanced;
  utils::hook::detour dispatch;
};
context_hooks immediate_hooks;
context_hooks deferred_hooks;
utils::hook::detour create_pixel_shader_hook;
utils::hook::detour create_deferred_context_hook;

int32_t current_mode() {
  if (!mode) {
    return 0;
  }
  return std::clamp(mode.get_int(), 0,
                    static_cast<int32_t>(std::size(RENDER_PERCENT)) - 1);
}

// FSR has nothing to do until the game draws at the size that goes with the
// mode, which the graphics settings menu sets along with it
bool resolution_matches() {
  return *game::r_sceneresolutionmultiplier &&
         game::r_sceneresolutionmultiplier->get_int() ==
             static_cast<int32_t>(RENDER_PERCENT[current_mode()]);
}

settings current_settings() {
  settings result;
  result.render_percent = RENDER_PERCENT[current_mode()];
  if (sharpness) {
    result.sharpness_stops = SHARPNESS_STOPS[std::clamp(
        sharpness.get_int(), 0,
        static_cast<int32_t>(std::size(SHARPNESS_STOPS)) - 1)];
  }
  return result;
}

const char *name_of(const outcome result) {
  switch (result) {
  case outcome::not_a_match:
    return "not the upscale";
  case outcome::reads_position:
    return "left alone, the shader reads its position";
  case outcome::unsupported:
    return "left alone, unsupported target format";
  case outcome::failed:
    return "left alone, Direct3D error";
  case outcome::upscaled:
    return "UPSCALED";
  }
  return "";
}

// Returns true if the draw has been done
template <typename Draw>
bool handle_draw(ID3D11DeviceContext *context, const char *call,
                 const UINT vertices, const Draw &game_draw) {
  if (inside_filters || current_mode() == 0) {
    return false;
  }
  report::count(call);
  if (vertices > MAX_FULLSCREEN_VERTICES) {
    if (report::active() &&
        upscaler::stretches_picture(context, screen_width, screen_height,
                                    current_settings())) {
      report::add_draw(context, call, vertices,
                       "left alone, too many vertices");
    }
    return false;
  }

  outcome result = outcome::not_a_match;
  if (!done_this_frame && !given_up) {
    const std::lock_guard lock(upscaler_mutex);
    inside_filters = true;
    result = scaler.draw(context, screen_width, screen_height,
                         current_settings(), game_draw);
    inside_filters = false;
    if (result == outcome::upscaled) {
      done_this_frame = true;
    } else if (result == outcome::failed) {
      given_up = true;
      printf("[FSR] Direct3D error, using the game's own scaling.\n");
    }
  }
  if (report::active()) {
    report::add_draw(context, call, vertices, name_of(result));
  }
  return result == outcome::upscaled;
}

template <context_hooks &Hooks>
void STDMETHODCALLTYPE draw_stub(ID3D11DeviceContext *context,
                                 const UINT vertices, const UINT start) {
  const auto draw = [&] { Hooks.draw.invoke<void>(context, vertices, start); };
  if (!handle_draw(context, "Draw", vertices, draw)) {
    draw();
  }
}

template <context_hooks &Hooks>
void STDMETHODCALLTYPE draw_indexed_stub(ID3D11DeviceContext *context,
                                         const UINT indices, const UINT start,
                                         const INT base) {
  const auto draw = [&] {
    Hooks.draw_indexed.invoke<void>(context, indices, start, base);
  };
  if (!handle_draw(context, "DrawIndexed", indices, draw)) {
    draw();
  }
}

// The game draws nearly everything with the instanced calls, even one quad
template <context_hooks &Hooks>
void STDMETHODCALLTYPE draw_instanced_stub(ID3D11DeviceContext *context,
                                           const UINT vertices,
                                           const UINT instances,
                                           const UINT start,
                                           const UINT start_instance) {
  const auto draw = [&] {
    Hooks.draw_instanced.invoke<void>(context, vertices, instances, start,
                                      start_instance);
  };
  if (!handle_draw(context, "DrawInstanced", vertices * instances, draw)) {
    draw();
  }
}

template <context_hooks &Hooks>
void STDMETHODCALLTYPE draw_indexed_instanced_stub(
    ID3D11DeviceContext *context, const UINT indices, const UINT instances,
    const UINT start, const INT base, const UINT start_instance) {
  const auto draw = [&] {
    Hooks.draw_indexed_instanced.invoke<void>(context, indices, instances,
                                              start, base, start_instance);
  };
  if (!handle_draw(context, "DrawIndexedInstanced", indices * instances,
                   draw)) {
    draw();
  }
}

template <context_hooks &Hooks>
void STDMETHODCALLTYPE dispatch_stub(ID3D11DeviceContext *context, const UINT x,
                                     const UINT y, const UINT z) {
  if (report::active()) {
    report::add_dispatch(context, x, y, z);
  }
  Hooks.dispatch.invoke<void>(context, x, y, z);
}

template <context_hooks &Hooks>
void hook_context(ID3D11DeviceContext *context) {
  void **vtable = *reinterpret_cast<void ***>(context);
  Hooks.draw.create(vtable[DRAW], draw_stub<Hooks>);
  Hooks.draw_indexed.create(vtable[DRAW_INDEXED], draw_indexed_stub<Hooks>);
  Hooks.draw_instanced.create(vtable[DRAW_INSTANCED],
                              draw_instanced_stub<Hooks>);
  Hooks.draw_indexed_instanced.create(vtable[DRAW_INDEXED_INSTANCED],
                                      draw_indexed_instanced_stub<Hooks>);
  Hooks.dispatch.create(vtable[DISPATCH], dispatch_stub<Hooks>);
}

HRESULT STDMETHODCALLTYPE create_pixel_shader_stub(ID3D11Device *device,
                                                   const void *bytecode,
                                                   const SIZE_T size,
                                                   ID3D11ClassLinkage *linkage,
                                                   ID3D11PixelShader **shader) {
  const HRESULT result = create_pixel_shader_hook.invoke<HRESULT>(
      device, bytecode, size, linkage, shader);
  if (SUCCEEDED(result) && shader && *shader) {
    upscaler::remember_shader(*shader, bytecode, size);
    report::remember_shader(*shader, bytecode, size);
  }
  return result;
}

HRESULT STDMETHODCALLTYPE create_deferred_context_stub(
    ID3D11Device *device, const UINT flags, ID3D11DeviceContext **context) {
  const HRESULT result =
      create_deferred_context_hook.invoke<HRESULT>(device, flags, context);
  if (SUCCEEDED(result) && context && *context) {
    static std::once_flag hooked;
    std::call_once(hooked, [&] {
      void **vtable = *reinterpret_cast<void ***>(*context);
      if (vtable[DRAW] != immediate_hooks.draw.get_place()) {
        hook_context<deferred_hooks>(*context);
      }
    });
  }
  return result;
}

void hook_device(ID3D11Device *device) {
  void **vtable = *reinterpret_cast<void ***>(device);
  create_pixel_shader_hook.create(vtable[DEVICE_CREATE_PIXEL_SHADER],
                                  create_pixel_shader_stub);
  create_deferred_context_hook.create(vtable[DEVICE_CREATE_DEFERRED_CONTEXT],
                                      create_deferred_context_stub);

  ID3D11DeviceContext *context = nullptr;
  device->GetImmediateContext(&context);
  hook_context<immediate_hooks>(context);
  context->Release();
}

// Says in the console, once for each change, whether FSR is working
void print_status() {
  static uint32_t missed_frames = 0;
  static int32_t last_mode = 0;
  static bool last_working = false;
  static bool told_mismatch = false;

  const int32_t now = current_mode();
  if (now != last_mode) {
    last_mode = now;
    last_working = false;
    missed_frames = 0;
    given_up = false;
    told_mismatch = false;
  }
  if (now == 0) {
    return;
  }
  if (!resolution_matches()) {
    last_working = false;
    missed_frames = 0;
    if (!told_mismatch) {
      told_mismatch = true;
      printf("[FSR] Not running: this level needs Render Resolution at %.0f%%. "
             "Pick FSR Upscaling in the graphics settings, which sets both.\n",
             RENDER_PERCENT[now]);
    }
    return;
  }
  told_mismatch = false;

  if (done_this_frame) {
    missed_frames = 0;
    if (!last_working) {
      last_working = true;
      printf("[FSR] On, drawing at %.0f%% and upscaling to %ux%u.\n",
             RENDER_PERCENT[now], screen_width.load(), screen_height.load());
    }
  } else if (++missed_frames == FRAMES_BEFORE_WARNING) {
    last_working = false;
    printf("[FSR] Found nothing to upscale, using the game's own scaling.\n");
  }
}
} // namespace

void attach(IDXGISwapChain *swap_chain) {
  // The overlay makes a tiny swap chain on another device to find Present
  DXGI_SWAP_CHAIN_DESC desc{};
  if (FAILED(swap_chain->GetDesc(&desc)) || desc.BufferDesc.Width < 320) {
    return;
  }
  ID3D11Device *device = nullptr;
  if (FAILED(swap_chain->GetDevice(IID_PPV_ARGS(&device)))) {
    return;
  }

  static std::once_flag hooked;
  std::call_once(hooked, [&] {
    try {
      hook_device(device);
    } catch (const std::exception &e) {
      given_up = true;
      printf("[FSR] Not available: %s\n", e.what());
    }
  });
  device->Release();
}

void end_frame(IDXGISwapChain *swap_chain) {
  DXGI_SWAP_CHAIN_DESC desc{};
  if (SUCCEEDED(swap_chain->GetDesc(&desc))) {
    screen_width = desc.BufferDesc.Width;
    screen_height = desc.BufferDesc.Height;
  }
  print_status();
  report::end_frame(current_mode() != 0 && resolution_matches(), screen_width,
                    screen_height);
  done_this_frame = false;
}

struct component final : client_component {
  DEFINE_COMPONENT_NAME("fsr");

  void post_unpack() override {
    mode = game::register_dvar_int(
        "boiii_fsr", 0, 0, static_cast<int32_t>(std::size(RENDER_PERCENT)) - 1,
        game::dvarFlags_e::ARCHIVE,
        "FSR upscaling: 0 = off, 1 = ultra quality, 2 = quality, "
        "3 = balanced, 4 = performance");
    sharpness = game::register_dvar_int(
        "boiii_fsrSharpness", 1, 0,
        static_cast<int32_t>(std::size(SHARPNESS_STOPS)) - 1,
        game::dvarFlags_e::ARCHIVE,
        "FSR sharpening: 0 = low, 1 = medium, 2 = high");
  }
};
} // namespace fsr

REGISTER_COMPONENT(fsr::component)
