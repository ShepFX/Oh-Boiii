#pragma once

#include <chrono>
#include <cstdint>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <utils/cryptography.hpp>

// The messages of the Free Run leaderboards, described in list-server/README.md
namespace free_run {
constexpr int BOARD_COUNT = 4;
constexpr size_t MAX_ROWS = 100;
constexpr size_t MAX_PLAYERS = 50;

struct run {
  int board{};    // 1 to 4: Alpha, Sidewinder, Infected and Blackout
  int64_t time{}; // Milliseconds, penalties included
  int faults{};
  int retries{};
  int bullets{};
};

struct row {
  int rank{};
  std::string player; // From get_player_key
  run result{};
  int64_t date{};
  std::string name;
};

struct page {
  int total{}; // Players on the board
  std::vector<row> rows;
};

struct submission {
  bool accepted{};
  bool improved{}; // False if an earlier run was as fast
  int rank{};
  std::string refusal;
};

struct shared_ghost_file {
  std::string hash; // Empty if the board has no ghost yet
  std::string file; // Empty if the hash is the one we knew
};

// What a player is called on the boards, which don't show player IDs
std::string get_player_key(uint64_t player_id);
// The name as the boards store it
std::string clean_name(const std::string &name);

class client {
public:
  // Gets each packet that arrives. Returns true once it has all of the answer
  using receiver = std::function<bool(std::string_view)>;
  // Sends a packet and hands over what comes back, until the receiver has it
  // all or the time is up
  using exchange = std::function<bool(const std::string &, const receiver &,
                                      std::chrono::milliseconds)>;

  explicit client(exchange exchange) : exchange_(std::move(exchange)) {}

  // Nothing if the server can't be reached
  std::optional<page> get_top(int board, int first_rank, size_t count);
  std::optional<page> get_players(int board,
                                  const std::vector<uint64_t> &player_ids);
  // Shows the server when a run began. It is needed to send the run's time
  std::optional<std::string> get_ticket(int board, uint64_t player_id);
  std::optional<submission> submit(const run &run, const std::string &ticket,
                                   const std::string &name,
                                   const utils::cryptography::ecc::key &key);

  // The ghost of the board's fastest run that has one. Nothing if the server
  // can't be reached, or stops answering halfway
  std::optional<shared_ghost_file> get_ghost(int board,
                                             const std::string &known_hash);
  // Offers the ghost of a time that is on the board. True if the server has it
  // or doesn't want it, so it needn't be sent again
  bool send_ghost(int board, int64_t time, const std::string &file,
                  const utils::cryptography::ecc::key &key);

  // Another server doesn't know what this one gave us
  void forget_server();

private:
  using clock = std::chrono::steady_clock;
  using reader = std::function<bool(std::string_view)>;

  std::mutex mutex_;
  exchange exchange_;
  std::string nonce_;
  clock::time_point nonce_received_{};

  bool ask(const std::string &command, const std::string &details,
           const std::string &answer, const reader &read, int attempts);
  bool refresh_nonce(int attempts);
  bool ask_with_nonce(const std::string &command, const std::string &details,
                      const std::string &answer, const reader &read);
  bool ask_about_ghost(const std::string &command, const std::string &details,
                       const reader &read, int attempts);
  std::optional<page> ask_for_rows(const std::string &command, int board,
                                   const std::string &details);
};
} // namespace free_run
