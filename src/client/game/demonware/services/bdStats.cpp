#include <std_include.hpp>

#include "bdStats.hpp"

#include <component/auth.hpp>
#include <component/free_run.hpp>

namespace demonware {
namespace {
constexpr uint32_t FIRST_FREE_RUN_BOARD = 0x7580;
// Every row of every board has this many columns
constexpr size_t COLUMN_COUNT = 10;

class leaderboard_row final : public bdTaskResult {
public:
  leaderboard_row(const uint64_t player_id, free_run::row row)
      : player_id_(player_id), row_(std::move(row)) {}

  void serialize(byte_buffer *buffer) override {
    const free_run::run &run = this->row_.result;
    buffer->write_uint64(this->player_id_);
    buffer->write_int64(run.time);
    buffer->write_uint64(static_cast<uint64_t>(this->row_.rank));
    buffer->write_string(this->row_.name);
    // Seconds since the last update
    buffer->write_uint32(static_cast<uint32_t>(
        std::clamp<int64_t>(time(nullptr) - this->row_.date, 0, UINT32_MAX)));

    const std::array<int, COLUMN_COUNT> columns{
        static_cast<int>(run.time), run.faults, run.retries, run.bullets};
    for (const int column : columns) {
      buffer->write_int32(column);
    }
  }

private:
  uint64_t player_id_;
  free_run::row row_;
};

// 0 for the game's other boards
int read_free_run_board(byte_buffer *buffer) {
  uint32_t id{};
  if (!buffer->read_uint32(&id) || id < FIRST_FREE_RUN_BOARD ||
      id >= FIRST_FREE_RUN_BOARD + free_run::BOARD_COUNT) {
    return 0;
  }
  return static_cast<int>(id - FIRST_FREE_RUN_BOARD) + 1;
}

// The boards don't tell other players' IDs, so the menus get the board key as
// one. It is as unique, and only players we asked for need their real ID
uint64_t get_row_id(const std::string &player,
                    const std::vector<uint64_t> &known_ids) {
  for (const uint64_t id : known_ids) {
    if (free_run::get_player_key(id) == player) {
      return id;
    }
  }
  return strtoull(player.c_str(), nullptr, 16);
}

void send_page(service_server *server, const uint8_t task,
               const std::optional<free_run::page> &page,
               const std::vector<uint64_t> &known_ids) {
  if (!page) {
    server
        ->create_reply(task, game::dw::bdLobbyErrorCode::SERVICE_NOT_AVAILABLE)
        .send();
    return;
  }
  auto reply = server->create_reply(task);
  for (const free_run::row &row : page->rows) {
    auto result = std::make_unique<leaderboard_row>(
        get_row_id(row.player, known_ids), row);
    reply.add(result);
  }
  reply.set_total(static_cast<uint32_t>(page->total));
  reply.send();
}
} // namespace

bdStats::bdStats() : service(4, "bdStats") {
  this->register_task(1, &bdStats::writeStats);
  this->register_task(2, &bdStats::deleteStats);
  this->register_task(3, &bdStats::readStatsByEntityIDs);
  this->register_task(4, &bdStats::readStatsByRank);
  this->register_task(5, &bdStats::readStatsByPivot);
  this->register_task(6, &bdStats::readStatsByRating);
  this->register_task(7, &bdStats::readStatsByMultipleRanks);
  this->register_task(8, &bdStats::readExternalTitleStats);
  this->register_task(10, &bdStats::readExternalTitleNamedStats);
  this->register_task(11, &bdStats::readStatsByLeaderboardIDsAndEntityIDs);
  this->register_task(12, &bdStats::readStatsByMultipleRatings);
  this->register_task(13, &bdStats::readStatsByEntityID);
  this->register_task(14, &bdStats::writeServerValidatedStats);
}

void bdStats::writeStats(service_server *server,
                         byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

void bdStats::deleteStats(service_server *server,
                          byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

// The players' own places: us and our friends
void bdStats::readStatsByEntityIDs(service_server *server,
                                   byte_buffer *buffer) const {
  const int board = read_free_run_board(buffer);
  if (!board) {
    server->create_reply(this->task_id()).send();
    return;
  }
  std::vector<uint64_t> ids;
  for (uint64_t id{}; buffer->has_more_data() && buffer->read_uint64(&id);) {
    ids.push_back(id);
  }

  free_run::page page{};
  for (size_t i = 0; i < ids.size(); i += free_run::MAX_PLAYERS) {
    const auto first = ids.begin() + static_cast<std::ptrdiff_t>(i);
    const size_t count = std::min(ids.size() - i, free_run::MAX_PLAYERS);
    auto part = free_run::get_players(
        board, {first, first + static_cast<std::ptrdiff_t>(count)});
    if (!part) {
      send_page(server, this->task_id(), std::nullopt, ids);
      return;
    }
    std::ranges::move(part->rows, std::back_inserter(page.rows));
  }
  std::ranges::sort(page.rows, {}, &free_run::row::rank);
  page.total = static_cast<int>(page.rows.size());
  send_page(server, this->task_id(), page, ids);
}

void bdStats::readStatsByRank(service_server *server,
                              byte_buffer *buffer) const {
  const int board = read_free_run_board(buffer);
  uint64_t first_rank{};
  uint32_t count{};
  if (!board || !buffer->read_uint64(&first_rank) ||
      !buffer->read_uint32(&count)) {
    server->create_reply(this->task_id()).send();
    return;
  }
  const int first =
      static_cast<int>(std::clamp<uint64_t>(first_rank, 1, 1'000'000));
  send_page(server, this->task_id(), free_run::get_top(board, first, count),
            {auth::get_client_key().get_hash()});
}

// The part of the board around a player, or its top if they aren't on it
void bdStats::readStatsByPivot(service_server *server,
                               byte_buffer *buffer) const {
  const int board = read_free_run_board(buffer);
  uint64_t player_id{};
  uint32_t count{};
  if (!board || !buffer->read_uint64(&player_id) ||
      !buffer->read_uint32(&count)) {
    server->create_reply(this->task_id()).send();
    return;
  }
  std::optional<free_run::page> page =
      free_run::get_players(board, {player_id});
  if (page) {
    const int rank = page->rows.empty() ? 1 : page->rows.front().rank;
    const int above =
        static_cast<int>(std::min<size_t>(count, free_run::MAX_ROWS) / 2);
    page = free_run::get_top(board, std::max(rank - above, 1), count);
  }
  send_page(server, this->task_id(), page, {player_id});
}

void bdStats::readStatsByRating(service_server *server,
                                byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

void bdStats::readStatsByMultipleRanks(service_server *server,
                                       byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

void bdStats::readExternalTitleStats(service_server *server,
                                     byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

void bdStats::readExternalTitleNamedStats(service_server *server,
                                          byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

void bdStats::readStatsByLeaderboardIDsAndEntityIDs(
    service_server *server, byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

void bdStats::readStatsByMultipleRatings(service_server *server,
                                         byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

void bdStats::readStatsByEntityID(service_server *server,
                                  byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}

void bdStats::writeServerValidatedStats(service_server *server,
                                        byte_buffer * /*buffer*/) const {
  // TODO:
  auto reply = server->create_reply(this->task_id());
  reply.send();
}
} // namespace demonware
