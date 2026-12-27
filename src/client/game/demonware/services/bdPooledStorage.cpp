#include <std_include.hpp>

#include "bdPooledStorage.hpp"

#include <game/demonware/servers/film_server.hpp>
#include <game/utils.hpp>

#include <utils/io.hpp>

namespace demonware {
namespace {
// Like "2026-12-27_20-15-03_mp_nuketown_x_tdm.demo"
std::string make_film_name() {
  const std::time_t now = std::time(nullptr);
  std::tm local_time{};
  localtime_s(&local_time, &now);

  std::ostringstream name;
  name << std::put_time(&local_time, "%Y-%m-%d_%H-%M-%S");
  for (const auto &part : {game::get_mapname(), game::gametype()}) {
    if (part && !part->empty()) {
      name << '_' << *part;
    }
  }
  name << ".demo";

  const std::string result = name.str();
  return film_server::is_valid_name(result) ? result : "film.demo";
}

std::string make_url(const std::string &host, const std::string &name) {
  return "http://" + host + "/" + name;
}
} // namespace

bdPooledStorage::bdPooledStorage() : service(58, "bdPooledStorage") {
  this->register_task(5, &bdPooledStorage::pre_upload);
  this->register_task(6, &bdPooledStorage::post_upload);
  this->register_task(17, &bdPooledStorage::pre_upload_summary);
  this->register_task(18, &bdPooledStorage::post_upload_summary);
}

void bdPooledStorage::pre_upload(service_server *server,
                                 byte_buffer * /*buffer*/) {
  // A summary can come a while after its film, but not several films later
  constexpr size_t max_films = 8;
  while (this->films_.size() >= max_films) {
    this->films_.erase(this->films_.begin());
  }

  const uint64_t id = ++this->last_id_; // 0 means there's no film
  const std::string &film = this->films_[id] = make_film_name();
  printf("[ Films ] Recording %s\n", film.data());

  auto result = std::make_unique<bdURL>();
  result->url = make_url(FILM_HOST, film);
  result->server_id = 0;
  result->server_filename = film;
  result->file_id = id;

  auto reply = server->create_reply(this->task_id());
  reply.add(result);
  reply.send();
}

void bdPooledStorage::post_upload(service_server *server,
                                  byte_buffer *buffer) const {
  auto result = std::make_unique<bdFileID>();
  buffer->read_uint64(&result->file_id);

  auto reply = server->create_reply(this->task_id());
  reply.add(result);
  reply.send();
}

void bdPooledStorage::pre_upload_summary(service_server *server,
                                         byte_buffer *buffer) const {
  uint64_t file_id{};
  uint32_t summary_size{}, value_count{};
  std::string thumbnail;
  buffer->read_uint64(&file_id);
  buffer->read_uint32(&summary_size);
  buffer->read_blob(&thumbnail);
  buffer->read_array_header(10, &value_count);

  const auto film = this->films_.find(file_id);
  if (film == this->films_.end()) {
    printf("[ Films ] Got the summary of an unknown film\n");
    server->create_reply(this->task_id(), game::dw::bdLobbyErrorCode::NO_FILE)
        .send();
    return;
  }
  const std::string &name = film->second;

  // Pairs of a tag and its value, saved as their count followed by the pairs.
  // Theater filters and sorts by them.
  buffer->set_use_data_types(false);
  const uint32_t tag_count = value_count / 2;
  std::string tags(reinterpret_cast<const char *>(&tag_count),
                   sizeof(tag_count));
  for (uint32_t i = 0; i < tag_count * 2; ++i) {
    uint64_t value{};
    if (!buffer->read_uint64(&value)) {
      break;
    }
    tags.append(reinterpret_cast<const char *>(&value), sizeof(value));
  }
  buffer->set_use_data_types(true);

  const std::filesystem::path &folder = film_server::folder();
  if (!utils::io::write_file(folder / (name + ".tags"), tags) ||
      !utils::io::write_file(folder / (name + ".thumbnail"), thumbnail)) {
    printf("[ Films ] Couldn't save the details of %s\n", name.data());
  }

  auto result = std::make_unique<bdURL>();
  result->url = make_url(SUMMARY_HOST, name + ".summary");
  result->server_id = 0;
  result->server_filename = name;
  result->file_id = file_id;

  auto reply = server->create_reply(this->task_id());
  reply.add(result);
  reply.send();
}

void bdPooledStorage::post_upload_summary(service_server *server,
                                          byte_buffer * /*buffer*/) const {
  server->create_reply(this->task_id()).send();
}
} // namespace demonware
