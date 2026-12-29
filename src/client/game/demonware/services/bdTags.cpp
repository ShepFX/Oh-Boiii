#include <std_include.hpp>

#include "bdTags.hpp"

#include <game/demonware/films.hpp>

namespace demonware {
bdTags::bdTags() : service(52, "bdTags") {
  this->register_task(5, &bdTags::search_by_tags);
}

void bdTags::search_by_tags(service_server *server,
                            byte_buffer * /*buffer*/) const {
  const std::vector<films::film> films = films::list();
  printf("[ Films ] Theater has %zu films\n", films.size());

  auto reply = server->create_reply(this->task_id());
  for (const films::film &film : films) {
    auto result = std::make_unique<bdFileID>();
    result->file_id = film.id;
    reply.add(result);
  }
  reply.send();
}
} // namespace demonware
