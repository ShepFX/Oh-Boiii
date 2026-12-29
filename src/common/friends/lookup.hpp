#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Puts together what several list servers say about our friends
namespace friend_lookup {
struct presence {
  uint64_t steam_id{};
  std::string token; // Empty while their party is closed to us
  std::string endpoint;
  // The list server checked that they have the key their ID is made from.
  // Otherwise it could be anyone
  bool proven{};
};

class lookup {
public:
  using server_id = uint64_t;

  lookup(const std::unordered_set<uint64_t> &steam_ids,
         std::unordered_set<server_id> servers);

  bool is_waiting_for(uint64_t steam_id) const;
  // Their party is open, and the server may still tell us how to join it
  void set_open(uint64_t steam_id, bool proven);
  void add_presence(server_id server, presence found);
  void add_status(server_id server, uint64_t steam_id, bool online,
                  bool proven);

  bool is_complete() const;
  // Friends who are missing from these are offline
  std::vector<presence> get_results() const;

private:
  struct entry {
    bool online{};
    bool proven{};
    bool done{};
    std::optional<presence> joinable;
    std::unordered_set<server_id> answered;
  };

  void add_answer(entry &entry, server_id server);

  std::unordered_set<server_id> servers_;
  std::unordered_map<uint64_t, entry> entries_;
};
} // namespace friend_lookup
