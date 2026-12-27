#pragma once

#include <server_browser/server_view.hpp>

#include <optional>
#include <string>
#include <vector>

// The servers behind the browser menu in data/ui_scripts/server_browser. This
// collects and orders them, so the menu only has to draw the rows in sight.
namespace server_browser {
enum class tab : uint8_t {
  all,
  multiplayer,
  zombies,
  campaign,
  favorites,
  recent,
  friends,
  lan,
  count
};

struct status {
  // Changes whenever the rows do
  uint32_t revision{};
  int32_t shown{};
  int32_t total{};
  bool refreshing{};
  // None of the server lists answered
  bool failed{};
  tab current_tab{};
  std::string search;
  filters filter;
  sorting sort;
};

struct row {
  server item;
  std::string map_name;
  std::string gametype_name;
  bool favorite{};
  // Not one of the game's own maps or its DLC
  bool custom_map{};
};

// Without force, only when the servers are getting old
void refresh(bool force);
status get_status();
std::optional<row> get_row(int32_t index);
// Keeps the rows where they are while servers are still coming in
void hold_order(bool hold);

void set_tab(tab tab);
void set_search(const std::string &search);
// Sorting by the same column again turns it around
void sort_by(column column);
void set_filters(const filters &filters);
std::vector<facet_option> get_options(facet facet);

void toggle_favorite(const std::string &address);
void add_recent(const std::string &address);

// Only the menus know what players call a map or game mode
struct unnamed {
  std::vector<std::string> maps;
  std::vector<std::string> gametypes;
};
unnamed get_unnamed();
void set_map_name(const std::string &map, const std::string &name);
void set_gametype_name(const std::string &gametype, const std::string &name);

// Players on all listed servers, or on those of one kind
int32_t count_players(std::optional<game_kind> kind);
} // namespace server_browser
