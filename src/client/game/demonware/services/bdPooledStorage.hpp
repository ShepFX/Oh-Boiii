#pragma once

#include "game/demonware/service.hpp"

namespace demonware {
// Where the game keeps its Theater films. The server records one film per match
// and sends it while the match runs. The summary, which Theater needs to list
// the film, follows at the end.
class bdPooledStorage final : public service {
public:
  static constexpr const char *FILM_HOST = "films.oh-boiii";
  static constexpr const char *SUMMARY_HOST = "film-summaries.oh-boiii";

  bdPooledStorage();

private:
  void pre_upload(service_server *server, byte_buffer *buffer);
  void post_upload(service_server *server, byte_buffer *buffer) const;
  void pre_upload_summary(service_server *server, byte_buffer *buffer) const;
  void post_upload_summary(service_server *server, byte_buffer *buffer) const;

  // By the ID each film got, which the game sends back with the rest
  std::map<uint64_t, std::string> films_;
  uint64_t last_id_ = 0;
};
} // namespace demonware
