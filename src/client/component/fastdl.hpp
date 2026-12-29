#pragma once

#include <fastdl/address_filter.hpp>
#include <game/game.hpp>

#include <cstdint>
#include <functional>
#include <optional>
#include <stop_token>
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
  std::optional<ipv4_address> address;
  std::vector<server_item> items;
};

enum class sync_result {
  // Nothing had to be downloaded, or the server doesn't offer downloads
  unchanged,
  updated,
  // Cancelled, failed or no longer wanted. The player was told why it failed.
  stopped,
};

// Brings the player's files in line with the server's in the background, then
// calls back on the main thread. A new call replaces the one before it.
void sync(server_content content, std::function<void(sync_result)> done);
bool is_syncing();
// The player can turn downloads off with cl_wwwDownload
bool downloads_enabled();
// Libraries can do anything on the player's PC, so they decide. Blocks until
// they have answered or `stop` is requested.
bool ask_about_libraries(const std::vector<std::string> &libraries,
                         const std::string &server,
                         const std::stop_token &stop);

// The port the dedicated server shares its files on, or 0
uint16_t hosted_port();
} // namespace fastdl
