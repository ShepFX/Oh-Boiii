#pragma once

#include "game/demonware/service.hpp"

namespace demonware {
class bdContentStreaming final : public service {
public:
  bdContentStreaming();

private:
  void get_film_details(service_server *server, byte_buffer *buffer) const;
  void get_film_download(service_server *server, byte_buffer *buffer) const;
  void unk2(service_server *server, byte_buffer *buffer) const;
  void list_all_publisher_files(service_server *server,
                                byte_buffer *buffer) const;
};
} // namespace demonware
