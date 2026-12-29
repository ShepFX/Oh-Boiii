#pragma once

#include <std_include.hpp>

namespace low_latency {
// Called on the main thread, right before the game starts a frame by reading
// the input
void before_input();
// Called around the call that shows a frame, on the thread that draws
void before_present(IDXGISwapChain *swap_chain, UINT sync_interval, UINT flags);
void after_present(UINT flags);
} // namespace low_latency
