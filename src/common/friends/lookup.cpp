#include "lookup.hpp"

#include <algorithm>
#include <utility>

namespace friend_lookup {
lookup::lookup(const std::unordered_set<uint64_t> &steam_ids,
               std::unordered_set<server_id> servers)
    : servers_(std::move(servers)) {
  for (const uint64_t steam_id : steam_ids)
    entries_.try_emplace(steam_id);
}

bool lookup::is_waiting_for(const uint64_t steam_id) const {
  const auto found = entries_.find(steam_id);
  return found != entries_.end() && !found->second.done;
}

void lookup::set_open(const uint64_t steam_id, const bool proven) {
  if (!is_waiting_for(steam_id))
    return;
  entry &entry = entries_[steam_id];
  entry.online = true;
  entry.proven |= proven;
}

void lookup::add_presence(const server_id server, presence found) {
  if (!is_waiting_for(found.steam_id))
    return;
  entry &entry = entries_[found.steam_id];
  entry.online = true;
  if (found.proven) {
    entry.proven = true;
    entry.joinable = std::move(found);
    entry.done = true;
    return;
  }
  // Another server may still know who is behind this ID
  if (!entry.joinable)
    entry.joinable = std::move(found);
  add_answer(entry, server);
}

void lookup::add_status(const server_id server, const uint64_t steam_id,
                        const bool online, const bool proven) {
  if (!is_waiting_for(steam_id))
    return;
  entry &entry = entries_[steam_id];
  entry.online |= online;
  entry.proven |= online && proven;
  add_answer(entry, server);
}

void lookup::add_answer(entry &entry, const server_id server) {
  entry.answered.insert(server);
  entry.done = std::ranges::all_of(servers_, [&entry](const server_id asked) {
    return entry.answered.contains(asked);
  });
}

bool lookup::is_complete() const {
  return std::ranges::all_of(entries_,
                             [](const auto &item) { return item.second.done; });
}

std::vector<presence> lookup::get_results() const {
  std::vector<presence> results;
  for (const auto &[steam_id, entry] : entries_) {
    // Once a server has checked our friend, a party under their ID that isn't
    // checked belongs to someone else
    if (entry.joinable && entry.joinable->proven == entry.proven)
      results.push_back(*entry.joinable);
    else if (entry.online)
      results.push_back({steam_id, {}, {}, entry.proven});
  }
  return results;
}
} // namespace friend_lookup
