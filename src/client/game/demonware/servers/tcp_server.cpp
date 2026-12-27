#include <std_include.hpp>

#include "tcp_server.hpp"

namespace demonware {
void tcp_server::connect() {
  in_queue_.access([](auto &queue) { queue.emplace(std::nullopt); });
  wake();
}

void tcp_server::handle_input(const char *buf, size_t size) {
  in_queue_.access(
      [&](auto &queue) { queue.emplace(std::in_place, buf, size); });
  wake();
}

size_t tcp_server::handle_output(char *buf, size_t size) {
  return out_stream_.access<size_t>([&](out_stream &stream) {
    const size_t count = std::min(size, stream.data.size() - stream.position);
    std::memcpy(buf, stream.data.data() + stream.position, count);
    stream.position += count;
    if (stream.position == stream.data.size()) {
      stream = {};
    }
    return count;
  });
}

bool tcp_server::pending_data() const {
  return out_stream_.access<bool>([](const out_stream &stream) {
    return stream.position < stream.data.size();
  });
}

void tcp_server::frame() {
  while (true) {
    std::optional<std::string> packet{};
    const auto result = this->in_queue_.access<bool>([&](auto &queue) {
      if (queue.empty()) {
        return false;
      }

      packet = std::move(queue.front());
      queue.pop();
      return true;
    });

    if (!result) {
      break;
    }

    try {
      if (packet) {
        this->handle(*packet);
      } else {
        this->handle_connect();
      }
    } catch (const std::exception &e) {
      printf("[DW]: %s could not handle a request: %s\n",
             this->get_name().data(), e.what());
    }
  }
}

void tcp_server::send(const std::string &data) {
  out_stream_.access([&](out_stream &stream) { stream.data += data; });
}

void tcp_server::discard_output() {
  out_stream_.access([](out_stream &stream) { stream = {}; });
}
} // namespace demonware
