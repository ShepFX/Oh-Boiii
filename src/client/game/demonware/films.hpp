#pragma once

#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

// The Theater films in the player's films folder, which a server recorded
namespace demonware::films {
struct film {
  uint64_t id; // Stays the same until the game closes
  std::filesystem::path path;
  uint32_t size;
  uint32_t create_time; // In seconds since 1970, like the game's own times
  uint32_t duration;    // In milliseconds
  uint8_t session_mode;
  std::string gametype;
  std::string map;
  std::string name;
};

const std::filesystem::path &folder();

// Newest first. Files that aren't complete films are left out.
std::vector<film> list();
std::optional<film> find(uint64_t id);
} // namespace demonware::films
