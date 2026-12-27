#include <std_include.hpp>

#include "server_list.hpp"
#include <loader/component_loader.hpp>

#include "command.hpp"

#include <utils/concurrency.hpp>
#include <utils/hook.hpp>
#include <utils/io.hpp>
#include <utils/string.hpp>

#include "network.hpp"
#include "scheduler.hpp"
#include "toast.hpp"

namespace server_list {
namespace {
utils::hook::detour lua_server_info_to_table_hook;

using clock = std::chrono::steady_clock;

constexpr std::chrono::milliseconds QUERY_TIMEOUT = 2s;
// How long a list that doesn't mark its last packet may stay quiet before it
// counts as finished
constexpr std::chrono::milliseconds PACKET_GAP = 250ms;
constexpr std::chrono::minutes HOST_LOOKUP_INTERVAL = 10min;

struct master_query {
  game::net::netadr_t address{};
  bool complete{false};
  std::optional<clock::time_point> last_packet{};
};

struct waiter {
  callback done{};
  progress_callback on_progress{};
};

struct state {
  std::vector<master_query> masters{};
  std::vector<waiter> waiters{};
  server_list found{};
  bool requesting{false};
  clock::time_point query_start{};
};

utils::concurrency::container<state> master_state;

utils::concurrency::container<server_list> favorite_servers{};
utils::concurrency::container<std::vector<game::net::netadr_t>>
    recent_servers{};

struct server_list_packet {
  std::vector<game::net::netadr_t> servers{};
  bool last{false};
};

// Each server is four address bytes, two port bytes and a backslash
constexpr size_t LIST_ENTRY_SIZE = 7;

size_t count_list_entries(const network::data_view &data, const size_t start) {
  size_t count = 0;
  for (size_t i = start + LIST_ENTRY_SIZE - 1;
       i < data.size() && data[i] == '\\'; i += LIST_ENTRY_SIZE) {
    ++count;
  }
  return count;
}

server_list_packet parse_server_list_data(const network::data_view &data) {
  constexpr std::string_view END_OF_LIST{"EOT\0\0\0", 6};
  const auto ends_list = [&](const size_t at) {
    return data.size() >= at + END_OF_LIST.size() &&
           std::memcmp(data.data() + at, END_OF_LIST.data(),
                       END_OF_LIST.size()) == 0;
  };

  // The list may open with a backslash. An address or port can contain that
  // byte too, so go by which start makes the whole packet line up
  const bool leading_separator =
      !data.empty() && data[0] == '\\' &&
      (ends_list(1) ||
       count_list_entries(data, 1) >= count_list_entries(data, 0));
  size_t at = leading_separator ? 1 : 0;

  server_list_packet result{};
  const auto add_server = [&] {
    uint32_t ip{};
    uint16_t port{};
    std::memcpy(&ip, data.data() + at, sizeof(ip));
    std::memcpy(&port, data.data() + at + sizeof(ip), sizeof(port));

    game::net::netadr_t address = network::address_from_ip(ip, ntohs(port));
    address.localNetID = game::net::netsrc_t::CLIENT1;
    result.servers.push_back(address);
    at += LIST_ENTRY_SIZE;
  };

  for (size_t left = count_list_entries(data, at); left > 0 && !ends_list(at);
       --left) {
    add_server();
  }
  result.last = ends_list(at);
  // Nothing follows the last server of a packet that isn't the last
  if (!result.last && data.size() == at + LIST_ENTRY_SIZE - 1) {
    add_server();
  }
  return result;
}

void handle_server_list_response(const game::net::netadr_t &target,
                                 const network::data_view &data) {
  server_list added{};
  std::vector<progress_callback> listeners{};

  master_state.access([&](state &s) {
    const auto master =
        std::ranges::find_if(s.masters, [&target](const master_query &m) {
          return network::are_addresses_equal(m.address, target);
        });
    if (!s.requesting || master == s.masters.end()) {
      return;
    }

    const server_list_packet packet = parse_server_list_data(data);
    master->last_packet = clock::now();
    master->complete = master->complete || packet.last;

    for (const game::net::netadr_t &server : packet.servers) {
      if (s.found.insert(server).second) {
        added.insert(server);
      }
    }
    if (!added.empty()) {
      for (const waiter &w : s.waiters) {
        if (w.on_progress) {
          listeners.push_back(w.on_progress);
        }
      }
    }
  });

  for (const progress_callback &on_progress : listeners) {
    on_progress(added);
  }
}

void finish_query_when_ready() {
  server_list found{};
  std::vector<waiter> waiters{};

  master_state.access([&](state &s) {
    if (!s.requesting) {
      return;
    }
    const clock::time_point now = clock::now();
    const bool all_answered =
        std::ranges::all_of(s.masters, [now](const master_query &m) {
          return m.complete ||
                 (m.last_packet && now - *m.last_packet >= PACKET_GAP);
        });
    if (!all_answered && now - s.query_start < QUERY_TIMEOUT) {
      return;
    }
    s.requesting = false;
    s.masters.clear();
    found = std::exchange(s.found, {});
    waiters = std::exchange(s.waiters, {});
  });

  for (const waiter &w : waiters) {
    if (w.done) {
      w.done(!found.empty(), found);
    }
  }
}

void lua_server_info_to_table_stub(game::lua::hks::lua_State *state,
                                   game::lobby::ServerInfo server_info,
                                   int index) {
  lua_server_info_to_table_hook.invoke(state, server_info, index);

  if (state) {
    const int32_t bot_count =
        atoi(game::info::Info_ValueForKey(server_info.tags, "bots"));
    game::lua::Lua_SetTableInt("botCount", bot_count, state);

    const int32_t rounds =
        atoi(game::info::Info_ValueForKey(server_info.tags, "rounds"));
    game::lua::Lua_SetTableInt("rounds", rounds, state);

    const char *campaign_str =
        game::info::Info_ValueForKey(server_info.tags, "campaign");

    game::lua::Lua_SetTableInt(
        "campaign",
        qboolean::from(campaign_str && !std::strcmp(campaign_str, "true")),
        state);
  }
}

constexpr std::string_view FAVOURITE_SERVERS_PATH =
    "boiii_players/user/favorite_servers.txt";

constexpr std::string_view RECENT_SERVERS_PATH =
    "boiii_players/user/recent_servers.txt";

void write_favorite_servers() {
  favorite_servers.access(
      [](const std::unordered_set<game::net::netadr_t> &servers) {
        std::string servers_buffer{};
        for (const game::net::netadr_t &itr : servers) {
          servers_buffer.append(
              utils::string::va("%i.%i.%i.%i:%hu\n", itr.ipv4.a, itr.ipv4.b,
                                itr.ipv4.c, itr.ipv4.d, itr.port));
        }

        utils::io::write_file(FAVOURITE_SERVERS_PATH, servers_buffer);
      });
}

void read_favorite_servers() {
  if (utils::io::file_exists(FAVOURITE_SERVERS_PATH)) {
    favorite_servers.access(
        [](std::unordered_set<game::net::netadr_t> &servers) {
          servers.clear();

          std::string data;
          if (utils::io::read_file(FAVOURITE_SERVERS_PATH, &data)) {
            const std::vector<std::string> srv =
                utils::string::split(data, '\n');
            for (const std::string &server_address : srv) {
              if (server_address.empty()) {
                continue;
              }
              const game::net::netadr_t server =
                  network::address_from_string(server_address);
              if (server.type != game::net::netadrtype_t::BAD) {
                servers.insert(server);
              }
            }
          }
        });
  }
}

void write_recent_servers() {
  recent_servers.access([](const std::vector<game::net::netadr_t> &servers) {
    std::string servers_buffer{};
    for (const game::net::netadr_t &itr : servers) {
      servers_buffer.append(utils::string::va("%i.%i.%i.%i:%hu\n", itr.ipv4.a,
                                              itr.ipv4.b, itr.ipv4.c,
                                              itr.ipv4.d, itr.port));
    }
    utils::io::write_file(RECENT_SERVERS_PATH, servers_buffer);
  });
}

void read_recent_servers() {
  if (utils::io::file_exists(RECENT_SERVERS_PATH)) {
    recent_servers.access([](std::vector<game::net::netadr_t> &servers) {
      servers.clear();
      servers.reserve(64);

      std::string data;
      if (utils::io::read_file(RECENT_SERVERS_PATH, &data)) {
        const std::vector<std::string> srv = utils::string::split(data, '\n');
        for (const std::string &server_address : srv) {
          if (!server_address.empty()) {
            game::net::netadr_t server =
                network::address_from_string(server_address);
            if (server.type != game::net::netadrtype_t::BAD) {
              servers.emplace_back(server);
              if (servers.size() >= 50) {
                break;
              }
            }
          }
        }
      }
    });
  }
}

constexpr std::string_view MASTER_SERVER_PATH =
    "boiii_players/user/master_servers.txt";

constexpr std::string_view LAN_SERVER_PATH =
    "boiii_players/user/lan_servers.txt";

std::string normalize_lan_input(std::string in) {
  in.erase(std::remove(in.begin(), in.end(), '\r'), in.end());
  in.erase(std::remove(in.begin(), in.end(), '\n'), in.end());
  if (in.empty()) {
    return {};
  }

  if (in.find(':') == std::string::npos) {
    in.append(":27017");
  }

  return in;
}

void add_lan_server_from_string(const std::string &in) {
  const std::string normalized = normalize_lan_input(in);
  if (!normalized.empty()) {
    const game::net::netadr_t addr = network::address_from_string(normalized);
    if (addr.type != game::net::netadrtype_t::BAD) {
      std::string data;
      utils::io::read_file(LAN_SERVER_PATH, &data);
      const std::vector<std::string> lines = utils::string::split(data, '\n');

      std::vector<std::string> out{};
      out.reserve(lines.size() + 1);

      bool already_present = false;
      for (const std::string &line : lines) {
        const std::string l = normalize_lan_input(line);
        if (!l.empty()) {
          if (l == normalized) {
            already_present = true;
          }
          out.emplace_back(l);
        }
      }

      if (!already_present) {
        out.emplace_back(normalized);
      }

      std::string write;
      for (const std::string &l : out) {
        write.append(l);
        write.push_back('\n');
      }
      utils::io::write_file(LAN_SERVER_PATH, write);
    }
  }
}
} // namespace

namespace {
// Oh-Boiii's own list comes first, then the ones shared with boiii-free
constexpr std::string_view DEFAULT_HOSTS[] = {
    "boiii.shep.rip:20810", "master.ezz.lol:20810", "m.ezz.lol:20810"};

// boiii-free and older builds saved their defaults to the file, where they
// would hide any change to ours
constexpr std::string_view LEGACY_DEFAULT_HOSTS[] = {"master.ezz.lol:20810",
                                                     "m.ezz.lol:20810"};

bool contains(const std::vector<game::net::netadr_t> &addresses,
              const game::net::netadr_t &address) {
  return std::ranges::any_of(addresses, [&](const game::net::netadr_t &known) {
    return known.addr == address.addr && known.port == address.port;
  });
}

struct master_host {
  std::string name{};
  game::net::netadr_t address{};
};

utils::concurrency::container<std::vector<master_host>> master_hosts{};
std::once_flag load_master_hosts_once{};

std::vector<std::string> read_master_host_names() {
  if (const std::optional<std::string> flag =
          utils::flags::get<std::string>("master-servers")) {
    std::vector<std::string> names = utils::string::split(*flag, ',');
    std::erase(names, "");
    std::string lines{};
    for (const std::string &name : names) {
      lines.append(name).push_back('\n');
    }
    utils::io::write_file(MASTER_SERVER_PATH, lines);
    return names;
  }

  std::vector<std::string> names{};
  std::string data{};
  if (utils::io::read_file(MASTER_SERVER_PATH, &data)) {
    for (const std::string &line : utils::string::split(data, '\n')) {
      if (std::string name = normalize_lan_input(line); !name.empty()) {
        names.push_back(std::move(name));
      }
    }
  }
  if (names.empty() || std::ranges::equal(names, LEGACY_DEFAULT_HOSTS)) {
    names.assign(std::begin(DEFAULT_HOSTS), std::end(DEFAULT_HOSTS));
  }
  return names;
}

// Looked up again now and then, so a list can move to another machine without
// every running server having to restart. A failed lookup keeps the last
// address that worked
void look_up_master_hosts() {
  for (const master_host &host : master_hosts.copy()) {
    const game::net::netadr_t address = network::address_from_string(host.name);
    if (address.type == game::net::netadrtype_t::BAD) {
      continue;
    }
    master_hosts.access([&](std::vector<master_host> &hosts) {
      for (master_host &h : hosts) {
        if (h.name == host.name) {
          h.address = address;
        }
      }
    });
  }
}

void load_master_hosts() {
  std::vector<master_host> hosts{};
  for (std::string &name : read_master_host_names()) {
    master_host host{std::move(name)};
    host.address.type = game::net::netadrtype_t::BAD;
    hosts.push_back(std::move(host));
  }
  master_hosts.access(
      [&](std::vector<master_host> &h) { h = std::move(hosts); });
  look_up_master_hosts();
}
} // namespace

std::vector<game::net::netadr_t> get_master_servers() {
  std::call_once(load_master_hosts_once, load_master_hosts);
  std::vector<game::net::netadr_t> addresses{};
  master_hosts.access([&](const std::vector<master_host> &hosts) {
    for (const master_host &host : hosts) {
      // Two names can lead to the same list
      if (host.address.type != game::net::netadrtype_t::BAD &&
          !contains(addresses, host.address)) {
        addresses.push_back(host.address);
      }
    }
  });
  return addresses;
}

std::vector<game::net::netadr_t> get_shared_masters() {
  std::vector<game::net::netadr_t> addresses = get_master_servers();
  std::vector<game::net::netadr_t> shared{};
  master_hosts.access([&](const std::vector<master_host> &hosts) {
    for (const master_host &host : hosts) {
      if (std::ranges::contains(LEGACY_DEFAULT_HOSTS, host.name)) {
        shared.push_back(host.address);
      }
    }
  });
  std::erase_if(addresses, [&](const game::net::netadr_t &address) {
    return !contains(shared, address);
  });
  return addresses;
}

std::vector<game::net::netadr_t> get_private_masters() {
  std::vector<game::net::netadr_t> addresses = get_master_servers();
  const std::vector<game::net::netadr_t> shared = get_shared_masters();
  std::erase_if(addresses, [&](const game::net::netadr_t &address) {
    return contains(shared, address);
  });
  return addresses;
}

bool all_answered(const std::vector<game::net::netadr_t> &asked,
                  std::vector<game::net::netadr_t> &answered,
                  const game::net::netadr_t &master) {
  if (!contains(answered, master)) {
    answered.push_back(master);
  }
  return std::ranges::all_of(asked, [&](const game::net::netadr_t &address) {
    return contains(answered, address);
  });
}

void request_servers(callback callback, progress_callback on_progress) {
  const std::vector<game::net::netadr_t> masters = get_master_servers();
  if (masters.empty()) {
    callback(false, {});
    return;
  }

  bool start = false;
  server_list found_so_far{};
  master_state.access([&](state &s) {
    s.waiters.push_back({std::move(callback), on_progress});
    if (s.requesting) {
      found_so_far = s.found;
      return;
    }

    start = true;
    s.requesting = true;
    s.query_start = clock::now();
    s.found.clear();
    s.masters.clear();
    for (const game::net::netadr_t &address : masters) {
      s.masters.push_back({address});
    }
  });

  if (start) {
    for (const game::net::netadr_t &address : masters) {
      network::send(address, "getservers",
                    utils::string::va("T7 %i full empty", PROTOCOL));
    }
  } else if (on_progress && !found_so_far.empty()) {
    on_progress(found_so_far);
  }
}

void add_favorite_server(game::net::netadr_t addr) {
  favorite_servers.access(
      [&addr](std::unordered_set<game::net::netadr_t> &servers) {
        servers.insert(addr);
      });
  write_favorite_servers();
}

void remove_favorite_server(game::net::netadr_t addr) {
  favorite_servers.access(
      [&addr](std::unordered_set<game::net::netadr_t> &servers) {
        for (auto it = servers.begin(); it != servers.end(); ++it) {
          if (network::are_addresses_equal(*it, addr)) {
            servers.erase(it);
            break;
          }
        }
      });
  write_favorite_servers();
}

utils::concurrency::container<server_list> &get_favorite_servers() {
  return favorite_servers;
}

std::vector<game::net::netadr_t> get_lan_servers() {
  std::string data;
  utils::io::read_file(LAN_SERVER_PATH, &data);
  std::vector<game::net::netadr_t> servers;
  for (const std::string &line : utils::string::split(data, '\n')) {
    const std::string host = normalize_lan_input(line);
    if (host.empty()) {
      continue;
    }
    const game::net::netadr_t addr = network::address_from_string(host);
    if (addr.type != game::net::netadrtype_t::BAD) {
      servers.push_back(addr);
    }
  }
  return servers;
}

void add_recent_server(game::net::netadr_t addr) {
  recent_servers.access([&addr](std::vector<game::net::netadr_t> &servers) {
    for (std::vector<game::net::netadr_t>::iterator it = servers.begin();
         it != servers.end(); ++it) {
      if (network::are_addresses_equal(*it, addr)) {
        servers.erase(it);
        break;
      }
    }

    servers.insert(servers.begin(), addr);
    if (servers.size() > 50) {
      servers.resize(50);
    }
  });

  write_recent_servers();
}

void remove_recent_server(game::net::netadr_t addr) {
  recent_servers.access([&addr](std::vector<game::net::netadr_t> &servers) {
    for (std::vector<game::net::netadr_t>::iterator it = servers.begin();
         it != servers.end(); ++it) {
      if (network::are_addresses_equal(*it, addr)) {
        servers.erase(it);
        break;
      }
    }
  });

  write_recent_servers();
}

utils::concurrency::container<recent_list> &get_recent_servers() {
  return recent_servers;
}

struct component final : generic_component {
  DEFINE_COMPONENT_NAME("server_list");

  void post_unpack() override {
    scheduler::loop(
        [] {
          std::call_once(load_master_hosts_once, load_master_hosts);
          look_up_master_hosts();
        },
        scheduler::pipeline::slow, HOST_LOOKUP_INTERVAL);

    if (game::is_server()) {
      return;
    }

    network::on("getServersResponse",
                [](const game::net::netadr_t &target,
                   const network::data_view &data,
                   [[maybe_unused]] game::LocalClientNum_t clientNum) {
                  handle_server_list_response(target, data);
                });

    // On the main thread like the replies, so callers get their servers in
    // order
    scheduler::loop(finish_query_when_ready, scheduler::pipeline::main, 50ms);

    lua_server_info_to_table_hook.create(game::select(0x141F13590, 0x0),
                                         lua_server_info_to_table_stub);

    scheduler::once(
        [] {
          read_favorite_servers();
          read_recent_servers();
        },
        scheduler::pipeline::main);

    command::add("lan_add", [](const command::params &params) {
      if (params.size() > 1) {
        add_lan_server_from_string(params.get(1));
        toast::show("Server List",
                    utils::string::va("Added LAN server: %s", params.get(1)),
                    "t7_icon_connect_overlays");
      }
    });
  }

  void pre_destroy() override {
    master_state.access([](state &s) {
      s.requesting = false;
      s.masters.clear();
      s.waiters.clear();
      s.found.clear();
    });
  }
};
} // namespace server_list

REGISTER_COMPONENT(server_list::component)
