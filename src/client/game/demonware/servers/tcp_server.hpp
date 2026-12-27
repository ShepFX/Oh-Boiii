#pragma once

#include "base_server.hpp"
#include <utils/concurrency.hpp>

namespace demonware {
class tcp_server : public base_server {
public:
  using base_server::base_server;

  void handle_input(const char *buf, size_t size);
  size_t handle_output(char *buf, size_t size);
  bool pending_data() const;
  void frame() override;

protected:
  virtual void handle(const std::string &data) = 0;

  void send(const std::string &data);
  void discard_output();

private:
  utils::concurrency::container<data_queue> in_queue_;
  // Data for the game. What comes before `position` was already read.
  struct out_stream {
    std::string data;
    size_t position = 0;
  };

  utils::concurrency::container<out_stream> out_stream_;
};
} // namespace demonware
