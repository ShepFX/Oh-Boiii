#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace bans {
struct ban {
  uint32_t number{};
  uint64_t player_id{};
  // Empty if the player didn't send one
  std::string hardware_id{};
  std::string name{};
  std::string reason{};
  // Unix time
  int64_t created{};
};

class ban_list {
public:
  // Nothing if the text isn't a valid list, so that a typo in the file is
  // reported rather than read as no bans
  static std::optional<ban_list> parse(const std::string &json);
  std::string serialize() const;

  const ban *find(uint64_t player_id,
                  const std::optional<std::string> &hardware_id) const;
  // Gives the ban its number
  const ban &add(ban entry);
  bool remove(uint32_t number);

  const std::vector<ban> &entries() const { return this->bans_; }

private:
  std::vector<ban> bans_{};
};
} // namespace bans
