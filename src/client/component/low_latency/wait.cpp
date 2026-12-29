#include <std_include.hpp>

#include "wait.hpp"

namespace low_latency {
namespace {
constexpr pacer::duration TIMER_ERROR = 0.5ms;
}

void wait_for(const pacer::duration time) {
  if (time <= pacer::duration::zero()) {
    return;
  }
  const auto end = pacer::clock::now() +
                   std::chrono::duration_cast<pacer::clock::duration>(time);

  static const HANDLE timer = CreateWaitableTimerExW(
      nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION,
      TIMER_ALL_ACCESS);
  if (timer && time > TIMER_ERROR) {
    LARGE_INTEGER due{};
    due.QuadPart =
        -static_cast<LONGLONG>((time - TIMER_ERROR).count() * 10'000.0);
    SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
    WaitForSingleObject(timer, INFINITE);
  }
  while (pacer::clock::now() < end) {
    YieldProcessor();
  }
}
} // namespace low_latency
