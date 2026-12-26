#pragma once

#include <game/game.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace fastdl {
struct server_item {
  game::ZoneType type{};
  // The folder name on the server
  std::string name;
  std::string workshop_id;
};

struct server_content {
  std::string server_name;
  std::vector<std::string> base_urls;
  std::vector<server_item> items;
};

enum class sync_result {
  // Nothing had to be downloaded, or the server doesn't offer downloads
  unchanged,
  updated,
  // Cancelled, failed or no longer wanted. The player was told why.
  stopped,
};

// Brings the player's files in line with the server's in the background, then
// calls back on the main thread. A new call replaces the one before it.
void sync(server_content content, std::function<void(sync_result)> done);
bool is_syncing();

// The port the dedicated server shares its files on, or 0
uint16_t hosted_port();
} // namespace fastdl
