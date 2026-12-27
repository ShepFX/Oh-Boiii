#pragma once

#include <std_include.hpp>

namespace fsr {
// Called for every swap chain the game makes, before it draws anything
void attach(IDXGISwapChain *swap_chain);
// Called right before the game shows a frame
void end_frame(IDXGISwapChain *swap_chain);
} // namespace fsr
