#pragma once

#include "pacer.hpp"

namespace low_latency {
// More exact than Sleep, which can take up to 15 ms longer than asked
void wait_for(pacer::duration time);
} // namespace low_latency
