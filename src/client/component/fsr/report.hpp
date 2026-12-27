#pragma once

#include <std_include.hpp>

// Writes down one frame's fullscreen draws in the menu and one in a match the
// first time FSR is on, to %LOCALAPPDATA%\\<client folder>\\fsr. The game's
// renderer isn't documented, so this shows which draw stretches its picture.
namespace fsr::report {
bool active();
void remember_shader(ID3D11PixelShader *shader, const void *bytecode,
                     size_t size);
// Counts every draw, so a kind of call that is missed stands out
void count(const char *call);
void add_draw(ID3D11DeviceContext *context, std::string_view call,
              UINT vertices, std::string_view result);
void add_dispatch(ID3D11DeviceContext *context, UINT x, UINT y, UINT z);
void end_frame(bool fsr_on, UINT screen_width, UINT screen_height);
} // namespace fsr::report
