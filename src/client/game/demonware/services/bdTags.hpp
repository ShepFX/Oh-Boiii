#pragma once

#include "game/demonware/service.hpp"

namespace demonware {
// Finds shared files by their tags. Only Theater films are there to be found.
class bdTags final : public service {
public:
  bdTags();

private:
  void search_by_tags(service_server *server, byte_buffer *buffer) const;
};
} // namespace demonware
