#include <std_include.hpp>

#include "base_server.hpp"

#include <utils/cryptography.hpp>

#include <condition_variable>
#include <mutex>

namespace demonware {
namespace {
std::mutex wake_mutex;
std::condition_variable wake_signal;
bool woken = false;
} // namespace

base_server::base_server(std::string name) : name_(std::move(name)) {
  this->address_ =
      utils::cryptography::jenkins_one_at_a_time::compute(this->name_);
}

const std::string &base_server::get_name() const { return this->name_; }

uint32_t base_server::get_address() const { return this->address_; }

void base_server::wait_for_input() {
  std::unique_lock lock(wake_mutex);
  wake_signal.wait(lock, [] { return std::exchange(woken, false); });
}

void base_server::wake() {
  {
    std::lock_guard _(wake_mutex);
    woken = true;
  }
  wake_signal.notify_one();
}
} // namespace demonware
