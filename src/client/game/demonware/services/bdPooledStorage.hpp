#pragma once

#include "game/demonware/service.hpp"

namespace demonware {
// Gives Theater the details of films, and says where to get them
class bdPooledStorage final : public service {
public:
  bdPooledStorage();

  // The game's other file storage has these too
  static void send_details(service_server *server, uint8_t task_id,
                           byte_buffer *buffer);
  static void send_download(service_server *server, uint8_t task_id,
                            byte_buffer *buffer);

private:
  void get_details(service_server *server, byte_buffer *buffer) const;
  void get_download(service_server *server, byte_buffer *buffer) const;
};
} // namespace demonware
