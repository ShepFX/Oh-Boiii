#include <std_include.hpp>

#include "bdPooledStorage.hpp"

#include <game/demonware/films.hpp>
#include <game/demonware/servers/film_server.hpp>

namespace demonware {
namespace {
enum film_tag : uint64_t {
  TAG_GAMETYPE = 1,
  TAG_MAP = 2,
  TAG_CATEGORY = 3,
  TAG_PLAYLIST = 6,
  TAG_SESSION_MODE = 13,
  TAG_LIVESTREAM = 20,
};
constexpr uint16_t film_category = 10;

// The IDs from the game's own map and game type tables
const std::unordered_map<std::string_view, uint64_t> map_ids = {
    {"mp_biodome", 100},         {"mp_spire", 101},
    {"mp_sector", 102},          {"mp_apartments", 103},
    {"mp_chinatown", 104},       {"mp_veiled", 105},
    {"mp_havoc", 106},           {"mp_ethiopia", 107},
    {"mp_infection", 108},       {"mp_metro", 109},
    {"mp_redwood", 110},         {"mp_stronghold", 111},
    {"mp_freerun_01", 112},      {"mp_freerun_02", 113},
    {"mp_freerun_03", 114},      {"mp_freerun_04", 115},
    {"mp_nuketown_x", 116},      {"mp_redwood_ice", 117},
    {"mp_veiled_heyday", 118},   {"mp_rise", 30100},
    {"mp_waterpark", 30101},     {"mp_skyjacked", 30102},
    {"mp_crucible", 30103},      {"mp_kung_fu", 40100},
    {"mp_conduit", 40101},       {"mp_aerospace", 40102},
    {"mp_banzai", 40103},        {"mp_arena", 50100},
    {"mp_shrine", 50101},        {"mp_cryogen", 50102},
    {"mp_rome", 50103},          {"mp_ruins", 60100},
    {"mp_miniature", 60101},     {"mp_western", 60102},
    {"mp_city", 60103},          {"mp_jungle2", 120100},
    {"mp_firingrange2", 120101}, {"mp_mountain2", 120102},
    {"mp_slums2", 120103},       {"zm_zod", 0},
    {"zm_factory", 10000},       {"zm_castle", 30000},
    {"zm_island", 40000},        {"zm_stalingrad", 50000},
    {"zm_genesis", 60000},       {"zm_prototype", 70000},
    {"zm_asylum", 70001},        {"zm_sumpf", 70002},
    {"zm_theater", 70003},       {"zm_cosmodrome", 70004},
    {"zm_temple", 70005},        {"zm_moon", 70006},
    {"zm_tomb", 70007},
};

const std::unordered_map<std::string_view, uint64_t> gametype_ids = {
    {"tdm", 1},         {"dm", 2},         {"sd", 3},          {"dom", 4},
    {"koth", 5},        {"dem", 6},        {"ctf", 7},         {"conf", 8},
    {"gun", 9},         {"ball", 10},      {"escort", 11},     {"clean", 12},
    {"fr", 40},         {"infect", 41},    {"prop", 42},       {"sas", 43},
    {"sniperonly", 44}, {"zclassic", 101}, {"zstandard", 102}, {"zgrief", 103},
    {"zcleansed", 104}, {"znml", 105},
};

#pragma pack(push, 1)
struct film_description {
  uint16_t version;
  char description[64];
  uint32_t duration;
  char author_name[16];
  uint64_t author_id;
  uint32_t create_time;
  uint64_t original_id;
  char name[32];
  uint8_t flags;
  uint8_t unused[116];
};
#pragma pack(pop)
static_assert(sizeof(film_description) == 255);

template <size_t Size>
void copy_text(char (&target)[Size], const std::string &text) {
  text.copy(target, Size - 1);
}

std::string make_description(const films::film &film) {
  film_description result{};
  result.version = 2;
  // Theater doesn't know the names of custom maps
  copy_text(result.description, map_ids.contains(film.map)
                                    ? film.name
                                    : film.name + " on " + film.map);
  result.duration = film.duration;
  copy_text(result.author_name, BRAND_NAME);
  result.create_time = film.create_time;
  copy_text(result.name, film.name);
  return {reinterpret_cast<const char *>(&result), sizeof(result)};
}

std::unique_ptr<bdFileMetaData> make_details(const films::film &film) {
  auto result = std::make_unique<bdFileMetaData>();
  result->file_id = film.id;
  result->create_time = film.create_time;
  result->modified_time = film.create_time;
  result->file_size = film.size;
  result->owner_id = 1;
  result->owner_name = BRAND_NAME;
  result->file_name = std::format("{:x}.demo", film.id);
  result->url = film_server::make_url(film.id);
  result->category = film_category;
  result->metadata = make_description(film);

  result->tags = {{TAG_CATEGORY, film_category},
                  {TAG_LIVESTREAM, 0},
                  {TAG_SESSION_MODE, film.session_mode},
                  {TAG_PLAYLIST, 0}};
  if (const auto map = map_ids.find(film.map); map != map_ids.end()) {
    result->tags.emplace_back(TAG_MAP, map->second);
  }
  if (const auto gametype = gametype_ids.find(film.gametype);
      gametype != gametype_ids.end()) {
    result->tags.emplace_back(TAG_GAMETYPE, gametype->second);
  }
  return result;
}
} // namespace

bdPooledStorage::bdPooledStorage() : service(58, "bdPooledStorage") {
  this->register_task(1, &bdPooledStorage::get_details);
  this->register_task(9, &bdPooledStorage::get_download);
}

void bdPooledStorage::send_details(service_server *server,
                                   const uint8_t task_id, byte_buffer *buffer) {
  uint32_t count = 0;
  buffer->read_array_header(10, &count);
  buffer->set_use_data_types(false);

  auto reply = server->create_reply(task_id);
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t id = 0;
    if (!buffer->read_uint64(&id)) {
      break;
    }
    if (const auto film = films::find(id)) {
      auto result = make_details(*film);
      reply.add(result);
    }
  }
  reply.send();
}

void bdPooledStorage::send_download(service_server *server,
                                    const uint8_t task_id,
                                    byte_buffer *buffer) {
  uint64_t id = 0;
  buffer->read_uint64(&id);

  const auto film = films::find(id);
  if (!film) {
    server->create_reply(task_id, game::dw::bdLobbyErrorCode::NO_FILE).send();
    return;
  }

  auto result = make_details(*film);
  auto reply = server->create_reply(task_id);
  reply.add(result);
  reply.send();
}

void bdPooledStorage::get_details(service_server *server,
                                  byte_buffer *buffer) const {
  send_details(server, this->task_id(), buffer);
}

void bdPooledStorage::get_download(service_server *server,
                                   byte_buffer *buffer) const {
  send_download(server, this->task_id(), buffer);
}
} // namespace demonware
