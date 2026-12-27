#pragma once

#include "base_server.hpp"
#include <optional>
#include <utils/concurrency.hpp>

namespace demonware {
class tcp_server : public base_server {
public:
  using base_server::base_server;

  // The game opened a new connection to this server
  void connect();
  void handle_input(const char *buf, size_t size);
  size_t handle_output(char *buf, size_t size);
  bool pending_data() const;
  void frame() override;

protected:
  virtual void handle(const std::string &data) = 0;
  virtual void handle_connect() {}

  void send(const std::string &data);
  void discard_output();

private:
  // An empty entry is a new connection
  utils::concurrency::container<std::queue<std::optional<std::string>>>
      in_queue_;
  // Data for the game. What comes before `position` was already read.
  struct out_stream {
    std::string data;
    size_t position = 0;
  };

  utils::concurrency::container<out_stream> out_stream_;
};
} // namespace demonware
