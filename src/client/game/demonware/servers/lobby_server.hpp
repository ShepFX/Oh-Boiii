#pragma once

#include "../service.hpp"
#include "service_server.hpp"
#include "tcp_server.hpp"

namespace demonware {
class lobby_server : public tcp_server, service_server {
public:
  lobby_server(std::string name);

  template <typename T> void register_service() {
    static_assert(std::is_base_of_v<service, T>,
                  "service must inherit from service");

    auto service = std::make_unique<T>();
    const uint8_t id = service->id();

    this->services_[id] = std::move(service);
  }

  void send_reply(reply *data) override;

private:
  std::unordered_map<uint8_t, std::unique_ptr<service>> services_;

  // Received data that isn't a whole message yet
  std::string received_;

  void handle(const std::string &packet) override;
  void handle_client_header(const std::string &packet);
  void handle_message(const std::string &message);
  void call_service(uint8_t id, const std::string &data);
};
} // namespace demonware
