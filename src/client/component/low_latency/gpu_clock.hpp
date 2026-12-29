#pragma once

#include "pacer.hpp"

#include <d3d11_4.h>
#include <dxgi1_6.h>

#include <mutex>
#include <thread>

namespace low_latency {
// Tells the pacer when each frame is shown and when the graphics card is done
// with it. Runs until the game exits, so it's never destroyed.
class gpu_clock {
public:
  explicit gpu_clock(pacer &target) : pacer_(target) {}
  gpu_clock(const gpu_clock &) = delete;
  gpu_clock &operator=(const gpu_clock &) = delete;

  // Both run on the thread that shows the frames. Returns false if the system
  // can't tell when the graphics card is done.
  bool before_present(IDXGISwapChain *swap_chain, bool vsync);
  void after_present();

  // Gives back what before_present changed
  void stop();

private:
  bool start(ID3D11Device *device);
  void limit_queue(bool limit);
  void watch();

  pacer &pacer_;
  ID3D11Device *device_{};
  ID3D11DeviceContext4 *context_{};
  UINT game_queue_length_{};
  bool failed_{};

  std::mutex fence_mutex_;
  ID3D11Fence *fence_{};
  HANDLE finished_{};
  std::thread watcher_;
};
} // namespace low_latency
