#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

// Decides which servers the browser shows and in what order. Knows nothing
// about the game or the network, so it can be tested on its own.
namespace server_browser {
enum class game_kind : uint8_t { multiplayer, zombies, campaign };

struct server {
  // "1.2.3.4:27017", which also identifies the server
  std::string address;
  std::string name;
  std::string description;
  std::string map;
  std::string gametype;
  std::string mod;
  game_kind kind{game_kind::multiplayer};
  int32_t players{}; // Without bots
  int32_t bots{};
  int32_t max_players{};
  int32_t ping{};
  int32_t round{};
  bool online{}; // Whether it has answered
  bool password{};
  bool hardcore{};
  bool dedicated{};
  // What a custom map's picture goes by: its Workshop ID, or else its folder
  std::string picture_id;
};

// The names players know maps and game modes by, by their internal names
using display_names = std::unordered_map<std::string, std::string>;

enum class player_filter : uint8_t {
  any,
  has_players,
  has_players_and_space,
  has_space,
  empty,
  count
};
enum class choice : uint8_t { any, no, yes, count };

struct filters {
  player_filter players{player_filter::any};
  int32_t max_ping{}; // 0 is no limit
  choice password{choice::any};
  choice hardcore{choice::any};
  choice dedicated{choice::any};
  std::string gametype;
  std::string map;
  // NO_MOD for servers without one
  std::string mod;

  [[nodiscard]] int32_t active_count() const;
  bool operator==(const filters &) const = default;
};

inline constexpr std::string_view NO_MOD = "-";

enum class column : uint8_t { name, map, gametype, players, ping, count };

struct sorting {
  column by{column::ping};
  bool descending{};
  bool operator==(const sorting &) const = default;
};

struct query {
  std::unordered_set<game_kind> kinds; // Empty for all
  std::string search;
  filters filter;
  sorting sort;
};

struct names {
  display_names maps;
  display_names gametypes;

  [[nodiscard]] std::string map(const std::string &id) const;
  [[nodiscard]] std::string gametype(const std::string &id) const;
};

std::string strip_colors(std::string_view text);
// Text from a server ends up in our menus, where codes other than colors could
// show images or buttons
std::string clean_text(std::string_view text, size_t max_length);

// Whether a server is on this tab at all, whatever the filters say
bool is_on_tab(const server &server, const query &query);
bool matches(const server &server, const query &query, const names &names);

// Servers already in previous_order keep their places, and new ones follow, so
// rows don't move away while someone is choosing one
std::vector<const server *>
build_view(const std::vector<const server *> &servers, const query &query,
           const names &names,
           const std::vector<std::string> &previous_order = {});

enum class facet : uint8_t { gametype, map, mod, count };

struct facet_option {
  std::string value; // Empty for any
  std::string label;
  int32_t servers{};
};

// What the servers that pass all the other filters have to choose from, the
// most common first
std::vector<facet_option>
list_options(const std::vector<const server *> &servers, const query &query,
             const names &names, facet facet);

// For remembering the filters and sorting between sessions
std::string save(const filters &filters, const sorting &sorting);
void load(std::string_view text, filters &filters, sorting &sorting);
} // namespace server_browser
