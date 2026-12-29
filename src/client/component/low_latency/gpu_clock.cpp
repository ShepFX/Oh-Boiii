#include <std_include.hpp>

#include "gpu_clock.hpp"

namespace low_latency {
namespace {
template <typename Interface> void release(Interface *&object) {
  if (object) {
    object->Release();
    object = nullptr;
  }
}

// How many finished frames may wait for the screen. Returns what it was.
UINT set_queue_length(ID3D11Device *device, const UINT length) {
  IDXGIDevice1 *dxgi_device = nullptr;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&dxgi_device)))) {
    return 0;
  }
  UINT previous = 0;
  dxgi_device->GetMaximumFrameLatency(&previous);
  dxgi_device->SetMaximumFrameLatency(length);
  dxgi_device->Release();
  return previous;
}
} // namespace

bool gpu_clock::before_present(IDXGISwapChain *swap_chain, const bool vsync) {
  ID3D11Device *device = nullptr;
  if (FAILED(swap_chain->GetDevice(IID_PPV_ARGS(&device)))) {
    return false;
  }
  if (device != device_) {
    this->stop();
    failed_ = !this->start(device);
  }
  device->Release();
  if (failed_) {
    return false;
  }

  this->limit_queue(vsync);
  const uint64_t frame = pacer_.present_started(pacer::clock::now(), vsync);
  // Showing the frame sends this to the graphics card along with it
  context_->Signal(fence_, frame);
  fence_->SetEventOnCompletion(frame, finished_);
  return true;
}

void gpu_clock::after_present() {
  if (fence_) {
    pacer_.present_finished(pacer::clock::now());
  }
}

void gpu_clock::stop() {
  if (device_) {
    this->limit_queue(false);
  }
  {
    const std::lock_guard lock(fence_mutex_);
    release(fence_);
  }
  release(context_);
  release(device_);
  failed_ = false;
  pacer_.reset();
}

bool gpu_clock::start(ID3D11Device *device) {
  device->AddRef();
  device_ = device;

  ID3D11Device5 *device5 = nullptr;
  if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device5)))) {
    return false;
  }
  ID3D11Fence *fence = nullptr;
  const HRESULT created =
      device5->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence));
  device5->Release();
  if (FAILED(created)) {
    return false;
  }

  ID3D11DeviceContext *context = nullptr;
  device->GetImmediateContext(&context);
  const HRESULT found = context->QueryInterface(IID_PPV_ARGS(&context_));
  context->Release();
  if (!finished_) {
    finished_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
  }
  if (FAILED(found) || !finished_) {
    fence->Release();
    return false;
  }

  {
    const std::lock_guard lock(fence_mutex_);
    fence_ = fence;
  }
  if (!watcher_.joinable()) {
    watcher_ = std::thread([this] { this->watch(); });
    SetThreadPriority(watcher_.native_handle(), THREAD_PRIORITY_HIGHEST);
  }
  return true;
}

// With VSync, finished frames wait for the screen, and the pacer only sees that
// once the queue is full. Without it a short queue would only cost frame rate.
void gpu_clock::limit_queue(const bool limit) {
  if (limit == (game_queue_length_ != 0)) {
    return;
  }
  if (limit) {
    game_queue_length_ = set_queue_length(device_, 1);
  } else {
    set_queue_length(device_, game_queue_length_);
    game_queue_length_ = 0;
  }
}

void gpu_clock::watch() {
  while (WaitForSingleObject(finished_, INFINITE) == WAIT_OBJECT_0) {
    const pacer::time_point now = pacer::clock::now();
    const std::lock_guard lock(fence_mutex_);
    if (fence_) {
      pacer_.gpu_finished(fence_->GetCompletedValue(), now);
    }
  }
}
} // namespace low_latency
