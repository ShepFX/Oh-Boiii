#pragma once

#include "tcp_server.hpp"

namespace demonware {
// Takes the place of the web storage the game gets its Theater films from. It
// asks for a film's ID, and for parts of it when the film is large.
class film_server final : public tcp_server {
public:
  static constexpr const char *HOST = "films.oh-boiii";

  using tcp_server::tcp_server;

  static std::string make_url(uint64_t film_id);

private:
  void handle(const std::string &packet) override;
  void handle_connect() override;
  void answer(const std::string &request);

  std::string received_;
};
} // namespace demonware
