#include <std_include.hpp>

#include "server_browser.hpp"

#include "friends.hpp"
#include "network.hpp"
#include "party.hpp"
#include "scheduler.hpp"
#include "server_list.hpp"
#include "workshop/workshop.hpp"

#include <steam/interfaces/matchmaking_servers.hpp>

#include <utils/concurrency.hpp>
#include <utils/info_string.hpp>
#include <utils/properties.hpp>
#include <utils/string.hpp>

namespace server_browser {
namespace {
using clock = std::chrono::steady_clock;

constexpr std::chrono::seconds OPEN_LIFETIME{15};
constexpr std::chrono::minutes PLAYER_COUNT_LIFETIME{5};
constexpr std::chrono::milliseconds LAN_WAIT{1500};
constexpr std::string_view SETTINGS_KEY = "server_browser";
constexpr std::string_view TAB_KEY = "server_browser_tab";
constexpr std::string_view DEAD_OPS_ARCADE_MAP = "cp_doa_bo3";

enum class source : uint8_t {
  internet,
  favorites,
  recent,
  friends,
  lan,
  count
};

struct listed_server {
  server item;
  uint32_t generation{};
};

struct server_source {
  std::unordered_map<std::string, listed_server> servers;
  // Goes up with every refresh, to tell which servers are still there
  uint32_t generation{};
  size_t pending{};
  bool listing{};
  bool failed{};
  std::optional<clock::time_point> refreshed;

  [[nodiscard]] bool refreshing() const { return listing || pending > 0; }
};

struct browser_state {
  std::array<server_source, static_cast<size_t>(source::count)> sources;
  tab current_tab{tab::all};
  std::string search;
  filters filter;
  sorting sort;
  names known_names;
  bool hold{};

  bool outdated{true};
  uint32_t revision{};
  std::vector<std::string> order;
  int32_t total{};

  server_source &get(const source from) {
    return sources[static_cast<size_t>(from)];
  }
};

source source_of(const tab tab) {
  switch (tab) {
  case tab::favorites:
    return source::favorites;
  case tab::recent:
    return source::recent;
  case tab::friends:
    return source::friends;
  case tab::lan:
    return source::lan;
  default:
    return source::internet;
  }
}

std::unordered_set<game_kind> kinds_of(const tab tab) {
  switch (tab) {
  case tab::multiplayer:
    return {game_kind::multiplayer};
  case tab::zombies:
    return {game_kind::zombies};
  case tab::campaign:
    return {game_kind::campaign};
  default:
    return {};
  }
}

utils::concurrency::container<browser_state> &get_state() {
  static utils::concurrency::container<browser_state> state;
  static std::once_flag loaded;
  std::call_once(loaded, [] {
    state.access([](browser_state &s) {
      load(utils::properties::load(SETTINGS_KEY).value_or(""), s.filter,
           s.sort);
      const int tab =
          atoi(utils::properties::load(TAB_KEY).value_or("").c_str());
      if (tab > 0 && tab < static_cast<int>(tab::count)) {
        s.current_tab = static_cast<server_browser::tab>(tab);
      }
    });
  });
  return state;
}

void save_settings(const browser_state &s) {
  scheduler::once(
      [settings = save(s.filter, s.sort),
       tab = std::to_string(static_cast<int>(s.current_tab))] {
        utils::properties::store(SETTINGS_KEY, settings);
        utils::properties::store(TAB_KEY, tab);
      },
      scheduler::pipeline::slow);
}

query make_query(const browser_state &s) {
  query result{};
  result.kinds = kinds_of(s.current_tab);
  result.search = s.search;
  result.sort = s.sort;
  // Friends come with a name and a status, so there's nothing else to filter
  if (s.current_tab != tab::friends) {
    result.filter = s.filter;
  }
  return result;
}

std::vector<const server *> list_servers(browser_state &s) {
  const server_source &from = s.get(source_of(s.current_tab));
  std::vector<const server *> result;
  result.reserve(from.servers.size());
  for (const auto &[address, listed] : from.servers) {
    result.push_back(&listed.item);
  }
  return result;
}

void update_view(browser_state &s) {
  if (!s.outdated) {
    return;
  }
  const std::vector<const server *> servers = list_servers(s);
  const query wanted = make_query(s);
  const std::vector<const server *> view =
      build_view(servers, wanted, s.known_names,
                 s.hold ? s.order : std::vector<std::string>{});
  s.order.clear();
  for (const server *item : view) {
    s.order.push_back(item->address);
  }
  s.total = static_cast<int32_t>(std::ranges::count_if(
      servers, [&](const server *item) { return is_on_tab(*item, wanted); }));
  s.outdated = false;
  ++s.revision;
}

// The player asked for something else, so the order may change
void reorder(browser_state &s) {
  s.outdated = true;
  s.hold = false;
}

int32_t to_count(const std::string &text) {
  return std::clamp(atoi(text.c_str()), 0, 999);
}

// Part of a file name later on, so nothing that could lead elsewhere
std::string find_picture_id(const utils::info_string &info,
                            const std::string &map) {
  constexpr size_t MAX_LENGTH = 64;
  for (const std::string &id : {info.get("workshop_id"), info.get("usermapId"),
                                utils::string::to_lower(map)}) {
    if (!id.empty() && id.size() <= MAX_LENGTH &&
        std::ranges::all_of(id, [](const char c) {
          return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
        })) {
      return id;
    }
  }
  return {};
}

game_kind find_kind(const game::eModes mode, const std::string &map) {
  // Dead Ops Arcade is made with campaign's files, but it's a zombies game
  if (mode == game::eModes::ZOMBIES || map == DEAD_OPS_ARCADE_MAP) {
    return game_kind::zombies;
  }
  return mode == game::eModes::CAMPAIGN ? game_kind::campaign
                                        : game_kind::multiplayer;
}

// Nothing if we couldn't join the server anyway
std::optional<server> read_server(const std::string &address,
                                  const utils::info_string &info,
                                  const uint32_t ping) {
  const int sub_protocol = atoi(info.get("sub_protocol").c_str());
  server result{};
  result.address = address;
  result.name = clean_text(info.get("hostname"), 128);
  result.description = clean_text(info.get("description"), 256);
  result.map = clean_text(info.get("mapname"), 64);
  result.picture_id = find_picture_id(info, result.map);
  result.gametype =
      utils::string::to_lower(clean_text(info.get("gametype"), 32));
  result.mod = clean_text(info.get("modName"), 64);
  if (result.mod == "usermaps") {
    // The folder custom maps are in, not a mod
    result.mod.clear();
  }
  if (atoi(info.get("protocol").c_str()) != PROTOCOL ||
      (sub_protocol != SUB_PROTOCOL && sub_protocol != SUB_PROTOCOL - 1) ||
      strip_colors(result.name).empty() || result.map.empty() ||
      result.gametype.empty() ||
      (result.map == "core_frontend" && info.get("lobby").empty())) {
    return {};
  }

  result.kind =
      find_kind(static_cast<game::eModes>(atoi(info.get("playmode").c_str())),
                result.map);
  result.bots = to_count(info.get("bots"));
  result.players = std::max(to_count(info.get("clients")) - result.bots, 0);
  result.max_players = to_count(info.get("sv_maxclients"));
  result.ping = static_cast<int32_t>(std::min<uint32_t>(ping, 999));
  result.round = to_count(info.get("rounds_played"));
  result.online = true;
  result.password = info.get("isPrivate") == "1";
  result.hardcore = info.get("hc") == "1";
  result.dedicated = info.get("dedicated") == "1";
  return result;
}

server offline_server(const std::string &address) {
  server result{};
  result.address = address;
  result.name = address;
  return result;
}

// Drops the servers that are gone, once everything has been heard from
void finish_refresh(browser_state &s, server_source &from) {
  if (from.refreshing()) {
    return;
  }
  if (!from.failed) {
    std::erase_if(from.servers, [&](const auto &entry) {
      return entry.second.generation != from.generation;
    });
  }
  s.outdated = true;
}

void add_server(browser_state &s, server_source &from, server item) {
  listed_server &listed = from.servers[item.address];
  listed.item = std::move(item);
  listed.generation = from.generation;
  s.outdated = true;
}

bool is_favorite(const game::net::netadr_t &address) {
  return server_list::get_favorite_servers().access<bool>(
      [&](const server_list::server_list &servers) {
        return std::ranges::any_of(
            servers, [&](const game::net::netadr_t &favorite) {
              return network::are_addresses_equal(favorite, address);
            });
      });
}

void handle_response(const source id, const uint32_t generation,
                     const bool success, const game::net::netadr_t &host,
                     const utils::info_string &info, const uint32_t ping) {
  const std::string address = network::address_to_string(host);
  const std::optional<server> item =
      success ? read_server(address, info, ping) : std::nullopt;
  get_state().access([&](browser_state &s) {
    server_source &from = s.get(id);
    if (from.generation != generation) {
      return;
    }
    --from.pending;
    if (id == source::favorites &&
        !is_favorite(network::address_from_string(address))) {
      // Removed while we waited for the answer
    } else if (item) {
      add_server(s, from, *item);
    } else if (id == source::favorites || id == source::recent) {
      // Still listed, as the player put it there
      const auto known = from.servers.find(address);
      server offline = known == from.servers.end() ? offline_server(address)
                                                   : known->second.item;
      offline.online = false;
      add_server(s, from, std::move(offline));
    }
    finish_refresh(s, from);
  });
}

template <typename Addresses>
void query_servers(const source id, const uint32_t generation,
                   const Addresses &addresses) {
  const bool current = get_state().access<bool>([&](browser_state &s) {
    server_source &from = s.get(id);
    if (from.generation != generation) {
      return false;
    }
    from.pending += addresses.size();
    return true;
  });
  if (!current) {
    return;
  }
  for (const game::net::netadr_t &address : addresses) {
    party::query_server(
        address,
        [id, generation](const bool success, const game::net::netadr_t &host,
                         const utils::info_string &info, const uint32_t ping) {
          handle_response(id, generation, success, host, info, ping);
        });
  }
}

void finish_listing(const source id, const uint32_t generation,
                    const bool success) {
  get_state().access([&](browser_state &s) {
    server_source &from = s.get(id);
    if (from.generation == generation) {
      from.listing = false;
      from.failed = !success;
      finish_refresh(s, from);
    }
  });
}

void list_internet(const uint32_t generation) {
  server_list::request_servers(
      [generation](const bool success,
                   const std::unordered_set<game::net::netadr_t> &) {
        finish_listing(source::internet, generation, success);
      },
      [generation](const std::unordered_set<game::net::netadr_t> &servers) {
        query_servers(source::internet, generation, servers);
      });
}

void list_friends(const uint32_t generation) {
  steam::request_friend_servers(
      [generation](const std::vector<steam::friend_server> &servers) {
        get_state().access([&](browser_state &s) {
          server_source &from = s.get(source::friends);
          if (from.generation != generation) {
            return;
          }
          for (const steam::friend_server &entry : servers) {
            server item = offline_server(entry.address);
            item.name = clean_text(entry.name, 96);
            item.description = entry.status;
            item.online = entry.joinable;
            add_server(s, from, std::move(item));
          }
        });
        finish_listing(source::friends, generation, true);
      });
}

void list_lan(const uint32_t generation) {
  party::find_lan_servers(
      [generation](const bool, const game::net::netadr_t &host,
                   const utils::info_string &info, const uint32_t ping) {
        const std::optional<server> item =
            read_server(network::address_to_string(host), info, ping);
        if (item) {
          get_state().access([&](browser_state &s) {
            server_source &from = s.get(source::lan);
            if (from.generation == generation) {
              add_server(s, from, *item);
            }
          });
        }
      });
  // Added by hand with lan_add, for networks where the search can't reach them
  query_servers(source::lan, generation, server_list::get_lan_servers());
  scheduler::once(
      [generation] { finish_listing(source::lan, generation, true); },
      scheduler::pipeline::async, LAN_WAIT);
}

void refresh_source(const source id, const clock::duration lifetime) {
  const uint32_t generation =
      get_state().access<uint32_t>([&](browser_state &s) -> uint32_t {
        server_source &from = s.get(id);
        const clock::time_point now = clock::now();
        if (from.refreshing() ||
            (from.refreshed && now - *from.refreshed < lifetime)) {
          return 0;
        }
        from.refreshed = now;
        from.listing = true;
        from.failed = false;
        return ++from.generation;
      });
  if (!generation) {
    return;
  }

  switch (id) {
  case source::favorites:
    query_servers(id, generation, server_list::get_favorite_servers().copy());
    finish_listing(id, generation, true);
    break;
  case source::recent:
    query_servers(id, generation, server_list::get_recent_servers().copy());
    finish_listing(id, generation, true);
    break;
  case source::friends:
    list_friends(generation);
    break;
  case source::lan:
    list_lan(generation);
    break;
  default:
    list_internet(generation);
    break;
  }
}
} // namespace

void refresh(const bool force) {
  const source id = get_state().access<source>([&](browser_state &s) {
    if (force) {
      reorder(s);
    }
    return source_of(s.current_tab);
  });
  refresh_source(id, force ? clock::duration{} : OPEN_LIFETIME);
}

status get_status() {
  return get_state().access<status>([](browser_state &s) {
    update_view(s);
    const server_source &from = s.get(source_of(s.current_tab));
    return status{.revision = s.revision,
                  .shown = static_cast<int32_t>(s.order.size()),
                  .total = s.total,
                  .refreshing = from.refreshing(),
                  .failed = from.failed,
                  .current_tab = s.current_tab,
                  .search = s.search,
                  .filter = s.filter,
                  .sort = s.sort};
  });
}

std::optional<row> get_row(const int32_t index) {
  std::optional<row> result = get_state().access<std::optional<row>>(
      [&](browser_state &s) -> std::optional<row> {
        if (index < 0 || static_cast<size_t>(index) >= s.order.size()) {
          return {};
        }
        const server_source &from = s.get(source_of(s.current_tab));
        const auto listed = from.servers.find(s.order[index]);
        if (listed == from.servers.end()) {
          return {};
        }
        const server &item = listed->second.item;
        return row{.item = item,
                   .map_name = s.known_names.map(item.map),
                   .gametype_name = s.known_names.gametype(item.gametype)};
      });
  if (result) {
    result->favorite =
        is_favorite(network::address_from_string(result->item.address));
    result->custom_map =
        !result->item.map.empty() && !workshop::is_stock_map(result->item.map);
  }
  return result;
}

void hold_order(const bool hold) {
  get_state().access([&](browser_state &s) { s.hold = hold; });
}

void set_tab(const tab tab) {
  get_state().access([&](browser_state &s) {
    if (s.current_tab == tab || tab >= tab::count) {
      return;
    }
    // A zombies map would leave nothing to see on the multiplayer tab
    if (kinds_of(s.current_tab) != kinds_of(tab)) {
      s.filter.map.clear();
      s.filter.gametype.clear();
    }
    s.current_tab = tab;
    reorder(s);
    save_settings(s);
  });
  refresh(false);
}

void set_search(const std::string &search) {
  get_state().access([&](browser_state &s) {
    s.search = search;
    reorder(s);
  });
}

void sort_by(const column column) {
  get_state().access([&](browser_state &s) {
    // The fullest servers are the interesting ones
    s.sort.descending =
        s.sort.by == column ? !s.sort.descending : column == column::players;
    s.sort.by = column;
    reorder(s);
    save_settings(s);
  });
}

void set_filters(const filters &filters) {
  get_state().access([&](browser_state &s) {
    s.filter = filters;
    reorder(s);
    save_settings(s);
  });
}

std::vector<facet_option> get_options(const facet facet) {
  return get_state().access<std::vector<facet_option>>([&](browser_state &s) {
    return list_options(list_servers(s), make_query(s), s.known_names, facet);
  });
}

void toggle_favorite(const std::string &address) {
  // A friend's row has a stand-in address
  if (friends::find_browser_route(address)) {
    return;
  }
  const game::net::netadr_t server = network::address_from_string(address);
  if (!network::is_ip_address(server)) {
    return;
  }
  const bool remove = is_favorite(server);
  if (remove) {
    server_list::remove_favorite_server(server);
  } else {
    server_list::add_favorite_server(server);
  }
  get_state().access([&](browser_state &s) {
    // Shows on the favorites tab right away, without asking the servers again
    server_source &favorites = s.get(source::favorites);
    if (remove) {
      favorites.servers.erase(address);
    } else {
      const server_source &from = s.get(source_of(s.current_tab));
      const auto listed = from.servers.find(address);
      if (listed != from.servers.end()) {
        add_server(s, favorites, server_browser::server{listed->second.item});
      }
    }
    favorites.refreshed.reset();
    s.outdated = true;
    s.hold = true;
  });
}

void add_recent(const std::string &address) {
  if (friends::find_browser_route(address)) {
    return;
  }
  const game::net::netadr_t server = network::address_from_string(address);
  if (!network::is_ip_address(server)) {
    return;
  }
  server_list::add_recent_server(server);
  get_state().access(
      [](browser_state &s) { s.get(source::recent).refreshed.reset(); });
}

unnamed get_unnamed() {
  return get_state().access<unnamed>([](browser_state &s) {
    std::unordered_set<std::string> maps;
    std::unordered_set<std::string> gametypes;
    for (const server *item : list_servers(s)) {
      if (!item->map.empty() && !s.known_names.maps.contains(item->map)) {
        maps.insert(item->map);
      }
      if (!item->gametype.empty() &&
          !s.known_names.gametypes.contains(item->gametype)) {
        gametypes.insert(item->gametype);
      }
    }
    return unnamed{{maps.begin(), maps.end()},
                   {gametypes.begin(), gametypes.end()}};
  });
}

void set_map_name(const std::string &map, const std::string &name) {
  get_state().access([&](browser_state &s) {
    s.known_names.maps[map] = name;
    s.outdated = true;
  });
}

void set_gametype_name(const std::string &gametype, const std::string &name) {
  get_state().access([&](browser_state &s) {
    s.known_names.gametypes[gametype] = name;
    s.outdated = true;
  });
}

int32_t count_players(const std::optional<game_kind> kind) {
  refresh_source(source::internet, PLAYER_COUNT_LIFETIME);
  return get_state().access<int32_t>([&](browser_state &s) {
    int32_t players = 0;
    for (const auto &[address, listed] : s.get(source::internet).servers) {
      if (!kind || listed.item.kind == *kind) {
        players += listed.item.players;
      }
    }
    return players;
  });
}
} // namespace server_browser
