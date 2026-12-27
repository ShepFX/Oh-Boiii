#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include "auth.hpp"
#include "bans.hpp"
#include "command.hpp"
#include "network.hpp"
#include "scheduler.hpp"
#include "toast.hpp"

#include <game/utils.hpp>

#include <bans/ban_list.hpp>
#include <bans/hardware_id.hpp>

#include <utils/concurrency.hpp>
#include <utils/io.hpp>
#include <utils/smbios.hpp>

namespace bans {
namespace {
using utils::cryptography::ecc::key;

constexpr const char *BANS_FILE = "boiii_players/user/bans.json";
// Hardware IDs are made for this key, so losing it undoes every hardware ban
constexpr const char *KEY_FILE = "boiii_players/user/hardware_ban.key";
constexpr int32_t SERVER_KEY_BITS = 256;

enum hardware_id_mode : int32_t {
  MODE_OFF = 0,
  MODE_ASK = 1,
  MODE_REQUIRE = 2
};
game::EngineDependentDvar sv_hardware_id;

struct offer {
  game::net::netadr_t server{};
  key server_key{};
  std::string id{};
};
utils::concurrency::container<offer> current_offer{};

utils::concurrency::container<std::unordered_map<game::XUID, std::string>>
    hardware_ids{};

// The last list that could be read
utils::concurrency::container<ban_list> last_bans{};

// Names the ID in a way that survives reinstalling Windows if it can
std::string get_machine() {
  const std::string board = utils::smbios::get_uuid();
  if (hardware_id::is_unique_board_uuid(board)) {
    return "board:" + board;
  }

  const std::string windows = auth::get_machine_guid();
  return windows.empty() ? std::string{} : "windows:" + windows;
}

std::optional<key> load_server_key() {
  key server_key{};
  if (utils::io::file_exists(KEY_FILE)) {
    std::string data{};
    if (utils::io::read_file(KEY_FILE, &data)) {
      server_key.deserialize(data);
    }
    if (!server_key.is_valid()) {
      // A new key would silently undo every hardware ban
      printf("[ Bans ] Can't read %s, so hardware IDs are off. Restore the "
             "file, or delete it to start again without the old hardware "
             "bans.\n",
             KEY_FILE);
      return std::nullopt;
    }
    return server_key;
  }

  server_key = utils::cryptography::ecc::generate_key(SERVER_KEY_BITS);
  if (!server_key.is_valid() ||
      !utils::io::write_file(KEY_FILE, server_key.serialize())) {
    printf("[ Bans ] Can't write %s, so hardware IDs are off\n", KEY_FILE);
    return std::nullopt;
  }
  return server_key;
}

const std::optional<key> &get_server_key() {
  static const std::optional<key> server_key = load_server_key();
  return server_key;
}

hardware_id_mode get_mode() {
  if (!game::is_server() || !sv_hardware_id || !get_server_key()) {
    return MODE_OFF;
  }
  return static_cast<hardware_id_mode>(sv_hardware_id.get_int());
}

// Read each time, so that servers sharing a folder share their bans and the
// file can be edited by hand
bool load_bans(ban_list &list) {
  if (!utils::io::file_exists(BANS_FILE)) {
    list = {};
    return true;
  }

  std::string data{};
  std::optional<ban_list> loaded{};
  if (utils::io::read_file(BANS_FILE, &data)) {
    loaded = ban_list::parse(data);
  }
  if (!loaded) {
    printf("[ Bans ] %s has a mistake in it and can't be read\n", BANS_FILE);
    return false;
  }

  list = std::move(*loaded);
  return true;
}

bool save_bans(const ban_list &list) {
  const std::filesystem::path path = BANS_FILE;
  std::filesystem::path new_path = path;
  new_path += ".new";

  std::error_code error{};
  if (utils::io::write_file(new_path, list.serialize())) {
    std::filesystem::rename(new_path, path, error);
    if (!error) {
      return true;
    }
  }

  printf("[ Bans ] Can't write %s\n", BANS_FILE);
  return false;
}

// Printable, and without what the game would read as formatting
std::string clean_text(std::string text) {
  std::erase_if(text,
                [](const char c) { return c < 32 || c > 126 || c == '%'; });
  return text;
}

template <typename T> std::optional<T> parse_number(const char *text) {
  T value{};
  const char *end = text + strlen(text);
  const auto [ptr, error] = std::from_chars(text, end, value);
  return error == std::errc{} && ptr == end ? std::optional(value)
                                            : std::nullopt;
}

void drop_player(const game::ClientNum_t client_num,
                 const game::XUID player_id) {
  scheduler::once(
      [client_num, player_id] {
        game::first_connected_client(
            [&](game::sv::client_s &client, const game::ClientNum_t index) {
              // Someone else may have the slot by now
              if (index != client_num || client.get_xuid() != player_id) {
                return false;
              }
              game::sv::SV_DropClient(&client, "EXE_DISCONNECTED", true, true);
              return true;
            });
      },
      scheduler::pipeline::server);
}

void ban_player(const command::params &params) {
  const std::optional<int32_t> number =
      params.size() > 1 ? parse_number<int32_t>(params[1]) : std::nullopt;
  if (!number) {
    printf("Usage: hwban <player number from status> [reason]\n");
    return;
  }

  const game::ClientNum_t client_num = static_cast<game::ClientNum_t>(*number);
  ban entry{.reason = clean_text(params.join(2)), .created = time(nullptr)};
  bool found = false;
  game::first_connected_client(
      [&](const game::sv::client_s &client, const game::ClientNum_t index) {
        if (index != client_num ||
            client.address.type == game::net::netadrtype_t::BOT) {
          return false;
        }
        entry.player_id = client.get_xuid();
        entry.name = clean_text(client.name);
        found = true;
        return true;
      });
  if (!found || entry.player_id == 0) {
    printf("There is no player %d\n", *number);
    return;
  }

  hardware_ids.access([&entry](const auto &ids) {
    const auto id = ids.find(entry.player_id);
    if (id != ids.end()) {
      entry.hardware_id = id->second;
    }
  });

  ban_list list{};
  if (!load_bans(list)) {
    return;
  }
  const ban added = list.add(std::move(entry));
  if (!save_bans(list)) {
    return;
  }

  printf("Banned %s (ban %u) by %s\n", added.name.c_str(), added.number,
         added.hardware_id.empty()
             ? "player ID only, as they sent no hardware ID"
             : "player ID and hardware ID");
  drop_player(client_num, added.player_id);
}

void unban_player(const command::params &params) {
  const std::optional<uint32_t> number =
      params.size() > 1 ? parse_number<uint32_t>(params[1]) : std::nullopt;
  if (!number) {
    printf("Usage: hwunban <ban number from hwbanlist>\n");
    return;
  }

  ban_list list{};
  if (!load_bans(list)) {
    return;
  }
  if (!list.remove(*number)) {
    printf("There is no ban %u\n", *number);
  } else if (save_bans(list)) {
    printf("Removed ban %u\n", *number);
  }
}

void list_bans() {
  ban_list list{};
  if (!load_bans(list)) {
    return;
  }

  printf("%zu bans\n", list.entries().size());
  for (const ban &entry : list.entries()) {
    printf("%u: %s, player ID %llx%s%s%s\n", entry.number, entry.name.c_str(),
           entry.player_id, entry.hardware_id.empty() ? "" : " and hardware ID",
           entry.reason.empty() ? "" : ", ", entry.reason.c_str());
  }
}

void forget_players_who_left() {
  std::unordered_set<game::XUID> connected{};
  // Players join in this same pipeline, so nobody is halfway through joining
  hardware_ids.access([&connected](auto &ids) {
    if (ids.empty()) {
      return;
    }
    game::foreach_connected_client(
        [&connected](const game::sv::client_s &client) {
          connected.emplace(client.get_xuid());
        });
    std::erase_if(ids, [&connected](const auto &entry) {
      return !connected.contains(entry.first);
    });
  });
}
} // namespace

void set_server_offer(const game::net::netadr_t &server,
                      const std::string_view data) {
  key server_key = hardware_id::read_offer(data);
  current_offer.access([&](offer &current) {
    // The ID takes a moment to make, so keep it for the retries
    if (!server_key.is_valid() || !(server_key == current.server_key)) {
      current.server_key = std::move(server_key);
      current.id.clear();
    }
    current.server = server;
  });
}

std::string get_sealed_hardware_id(const game::net::netadr_t &server) {
  bool is_new = false;
  std::string sealed = current_offer.access<std::string>([&](offer &current) {
    if (!current.server_key.is_valid() ||
        !network::are_addresses_equal(current.server, server)) {
      return std::string{};
    }

    if (current.id.empty()) {
      const std::string machine = get_machine();
      if (machine.empty()) {
        return std::string{};
      }
      current.id = hardware_id::derive(machine, current.server_key);
      is_new = true;
    }
    return hardware_id::seal(current.id, current.server_key);
  });

  if (is_new) {
    printf("[ Bans ] This server uses a scrambled hardware ID to enforce its "
           "bans. It gets an ID that is only for this server, not your "
           "serial numbers.\n");
    toast::info("Hardware ID", "This server uses a scrambled ID for bans");
  }
  return sealed;
}

std::string get_offer() {
  return get_mode() == MODE_OFF ? std::string{}
                                : hardware_id::create_offer(*get_server_key());
}

std::optional<std::string> open_hardware_id(const std::string &sealed) {
  return get_mode() == MODE_OFF ? std::nullopt
                                : hardware_id::open(sealed, *get_server_key());
}

std::string get_refusal(const game::XUID player_id,
                        const std::optional<std::string> &hardware_id) {
  if (!game::is_server()) {
    return {};
  }

  if (get_mode() == MODE_REQUIRE && !hardware_id) {
    return "This server needs a hardware ID. Update " BRAND_NAME " to join";
  }

  return last_bans.access<std::string>([&](ban_list &list) {
    // Leaves the list as it was if the file can't be read
    load_bans(list);
    const ban *entry = list.find(player_id, hardware_id);
    if (!entry) {
      return std::string{};
    }

    printf("[ Bans ] Refused %llx because of ban %u\n", player_id,
           entry->number);
    const std::string reason = clean_text(entry->reason);
    return reason.empty() ? "You are banned from this server"s
                          : "You are banned from this server: " + reason;
  });
}

void remember_player(const game::XUID player_id,
                     const std::optional<std::string> &hardware_id) {
  hardware_ids.access([&](auto &ids) {
    if (hardware_id) {
      ids[player_id] = *hardware_id;
    } else {
      ids.erase(player_id);
    }
  });
}

struct component final : server_component {
  DEFINE_COMPONENT_NAME("bans");

  void post_unpack() override {
    sv_hardware_id = game::register_dvar_int(
        "sv_hardwareId", MODE_ASK, MODE_OFF, MODE_REQUIRE,
        game::dvarFlags_e::NONE,
        "Scrambled hardware IDs for bans: 0 = off, 1 = ask players for one, "
        "2 = refuse players who don't send one");

    command::add("hwban", ban_player);
    command::add("hwunban", unban_player);
    command::add("hwbanlist", list_bans);

    scheduler::loop(forget_players_who_left, scheduler::pipeline::server, 1min);
  }
};
} // namespace bans

REGISTER_COMPONENT(bans::component)
