#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include "auth.hpp"
#include "bans.hpp"
#include "command.hpp"
#include "network.hpp"
#include "network_password.hpp"
#include "own_address.hpp"
#include "party.hpp"
#include "profile_infos.hpp"
#include "scheduler.hpp"
#include "sv.hpp"

#include <game/utils.hpp>

#include <utils/byte_buffer.hpp>
#include <utils/concurrency.hpp>
#include <utils/cryptography.hpp>
#include <utils/flags.hpp>
#include <utils/hook.hpp>
#include <utils/info_string.hpp>
#include <utils/io.hpp>
#include <utils/named_mutex.hpp>
#include <utils/properties.hpp>
#include <utils/rate_limiter.hpp>
#include <utils/smbios.hpp>
#include <utils/string.hpp>

#include <game/fragment_handler.hpp>

namespace auth {
game::EngineDependentDvar password;
game::lobby::LobbyClientPool<game::XUID> client_xuids{};
std::mutex client_xuids_mutex;

std::optional<int32_t> try_parse_int(const std::string_view &str) {
  int32_t value = 0;

  const char *first = str.data();
  const char *last = str.data() + str.size();

  auto [ptr, ec] = std::from_chars(first, last, value);

  return ec == std::errc{} && ptr == last ? std::optional(value) : std::nullopt;
}

std::string get_hdd_serial() {
  DWORD serial{};
  if (GetVolumeInformationA("C:\\", nullptr, 0, &serial, nullptr, nullptr,
                            nullptr, 0) == 0) {
    return {};
  }

  return utils::string::va("%08X", serial);
}

std::string get_hw_profile_guid() {
  HW_PROFILE_INFO info{};
  if (GetCurrentHwProfileA(&info) == 0) {
    return {};
  }

  return info.szHwProfileGuid;
}

std::string get_machine_guid() {
  char guid[256]{};
  DWORD size = sizeof(guid);
  const LSTATUS result = RegGetValueA(
      HKEY_LOCAL_MACHINE, "SOFTWARE\\Microsoft\\Cryptography", "MachineGuid",
      RRF_RT_REG_SZ | RRF_SUBKEY_WOW6464KEY, nullptr, guid, &size);
  if (result != ERROR_SUCCESS || size <= 1) {
    return {};
  }

  return std::string{guid, size - 1};
}

std::string get_key_entropy(game::ControllerIndex_t controllerIndex) {
  std::string entropy = utils::smbios::get_uuid();

  entropy.append(utils::smbios::get_uuid());
  entropy.append(get_machine_guid());
  entropy.append(get_hw_profile_guid());
  entropy.append(get_hdd_serial());

  if (entropy.empty()) {
    entropy.resize(32);
    utils::cryptography::random::get_data(entropy.data(), entropy.size());
  } else {
    // These names decide the player's ID, so changing them would lose their
    // stats and friends
    entropy.append(game::alias() ? "ezz-boiii-auth-alias-v2"
                                 : "ezz-boiii-auth-v2");
  }

  if (controllerIndex != game::ControllerIndex_t::CONTROLLER_INDEX_0) {
    uint32_t index_raw = static_cast<uint32_t>(controllerIndex);
    std::string index_str = utils::string::va("%X", index_raw);
    entropy.append(index_str);
  }

  return entropy;
}

static utils::named_mutex key_file_mutex{"ezz-boiii-auth-key-lock"};

std::filesystem::path key_file_path(game::ControllerIndex_t controllerIndex,
                                    bool isPublic = false) {
  std::string prefix = isPublic ? "ezz-public" : "ezz-private";
  if (game::alias()) {
    prefix += "-alias";
  }
  if (controllerIndex != game::CONTROLLER_INDEX_0) {
    prefix += "-" + std::to_string(static_cast<uint32_t>(controllerIndex));
  }
  std::string key_filename = prefix + ".key";
  return utils::properties::get_key_path() / key_filename;
}

bool load_key(const std::filesystem::path &key_path,
              utils::cryptography::ecc::key &key) {
  std::string data{};
  if (!utils::io::read_file(key_path, &data)) {
    return false;
  }

  key.deserialize(data);
  return key.is_valid();
}

bool write_key(const std::filesystem::path &key_path,
               const utils::cryptography::ecc::key &key) {
  std::filesystem::path temp_path = key_path;
  temp_path += ".new";

  const std::string serialized = key.serialize();
  if (serialized.empty() || !utils::io::write_file(temp_path, serialized)) {
    utils::io::remove_file(temp_path);
    return false;
  }

  utils::cryptography::ecc::key written_key{};
  if (!load_key(temp_path, written_key) ||
      written_key.get_hash() != key.get_hash()) {
    utils::io::remove_file(temp_path);
    return false;
  }

  if (MoveFileExW(temp_path.wstring().c_str(), key_path.wstring().c_str(),
                  MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) == 0) {
    utils::io::remove_file(temp_path);
    return false;
  }

  return true;
}

utils::cryptography::ecc::key
load_or_generate_key(game::ControllerIndex_t controllerIndex) {
  const std::unique_lock lock(key_file_mutex);
  const std::filesystem::path key_path = key_file_path(controllerIndex);
  std::filesystem::path backup_path = key_path;
  backup_path += ".bak";

  utils::cryptography::ecc::key key{};
  if (load_key(key_path, key)) {
    utils::cryptography::ecc::key backup_key{};
    if (!load_key(backup_path, backup_key) ||
        backup_key.get_hash() != key.get_hash()) {
      if (!write_key(backup_path, key)) {
        printf("Failed to back up cryptographic key!\n");
      }
    }

    return key;
  }

  if (load_key(backup_path, key)) {
    printf("Restoring cryptographic key from backup.\n");
    if (!write_key(key_path, key)) {
      printf("Failed to restore cryptographic key!\n");
    }

    return key;
  }

  key = utils::cryptography::ecc::generate_key(
      512, get_key_entropy(controllerIndex));
  if (!key.is_valid()) {
    throw std::runtime_error("Failed to generate cryptographic key!");
  }

  if (!write_key(key_path, key)) {
    printf("Failed to write cryptographic key!\n");
  } else if (!write_key(backup_path, key)) {
    printf("Failed to back up cryptographic key!\n");
  }

  return key;
}

utils::cryptography::ecc::key
get_key_internal(game::ControllerIndex_t controllerIndex) {
  const utils::cryptography::ecc::key key =
      load_or_generate_key(controllerIndex);

  std::filesystem::path key_path = key_file_path(controllerIndex, true);
  if (!utils::io::write_file(key_path.generic_string(), key.get_public_key())) {
    printf("Failed to write public key!\n");
  }

  return key;
}

utils::cryptography::ecc::key get_key(game::ControllerIndex_t controllerIndex) {
  return get_key_internal(controllerIndex);
}

inline constexpr size_t CHALLENGE_LENGTH = 32;
static std::mutex latest_challenge_mutex;
typedef array<uint8_t, CHALLENGE_LENGTH> challenge_t;
static challenge_t latest_challenge = {0};

// What a player signs to show which server they meant to join. A server
// that passes their answer on to another one gets nowhere, as that one isn't
// at this address. Always longer than a challenge, so a server can't ask for
// one of these by sending it as its challenge.
std::string join_message(const std::string_view challenge,
                         const std::string_view server_ip) {
  std::string message = "Oh-Boiii: I am joining the server at\n";
  message.append(server_ip);
  message.push_back('\n');
  message.append(challenge);
  return message;
}

std::string ip_text(const game::net::netadr_t &address) {
  return std::format("{}.{}.{}.{}", address.ipv4.a, address.ipv4.b,
                     address.ipv4.c, address.ipv4.d);
}

void set_challenge(const game::net::netadr_t &target,
                   const network::data_view &data,
                   game::LocalClientNum_t client_num) {
  // Anyone could otherwise have us sign a challenge of their choosing
  if (!game::is_client() ||
      !network::are_addresses_equal(target, party::get_connected_server())) {
    return;
  }

  {
    std::scoped_lock lock(latest_challenge_mutex);

    // We probably do not need to bother zeroing the latest_challenge bytes
    // first, as if an incomplete challenge has been received, this will cause
    // an error either way, cleanly handling this exceptional case for us.
    memcpy(latest_challenge, data.data(),

           std::min<size_t>(std::size(latest_challenge), data.size()));
  }

  // Servers that use hardware IDs add their offer after the challenge
  std::string offer{};
  if (data.size() > CHALLENGE_LENGTH) {
    offer.assign(data.begin() + CHALLENGE_LENGTH, data.end());
  }
  bans::set_server_offer(target, offer);

  for (game::LocalClientNum_t local_client_idx = game::LOCAL_CLIENT_0;
       local_client_idx < game::LOCAL_CLIENT_COUNT; local_client_idx++) {

    if (game::com::Com_LocalClient_IsBeingUsed(local_client_idx)) {
      game::connstate_t *client_connection_state =
          &game::cg::clientUIActives->actives[local_client_idx].connectionState;
      if (*client_connection_state == game::connstate_t::CHALLENGING) {
        *client_connection_state = game::connstate_t::CONNECTING;
      }
    }
  }
}

std::string serialize_connect_data(game::ControllerIndex_t controllerIndex,
                                   const game::net::netadr_t &server,
                                   const char *data, const int length) {

  std::string challenge;

  {
    std::scoped_lock lock(latest_challenge_mutex);
    challenge = std::string(
        const_cast<const char *>(reinterpret_cast<char *>(latest_challenge)),
        CHALLENGE_LENGTH);
  }

  utils::byte_buffer buffer{};
  buffer.write_string(get_key(controllerIndex).serialize(PK_PUBLIC));
  std::string signature = utils::cryptography::ecc::sign_message(
      get_key(controllerIndex), challenge);

  buffer.write_string(signature);

  profile_infos::get_profile_info()
      .value_or(profile_infos::profile_info{})
      .serialize(buffer);

  buffer.write_string(data);

  // Servers that don't use hardware IDs don't read this far
  const std::string hardware_id = bans::get_sealed_hardware_id(server);
  const bool names_server = network::is_ip_address(server);
  if (!hardware_id.empty() || names_server) {
    buffer.write_string(hardware_id);
  }

  // Last, as older servers don't know about it
  if (names_server) {
    const std::string ip = ip_text(server);
    buffer.write_string(ip);
    buffer.write_string(utils::cryptography::ecc::sign_message(
        get_key(controllerIndex), join_message(challenge, ip)));
    buffer.write_string(network_password::get_proof(server, challenge));
  }

  return buffer.move_buffer();
}

bool send_fragmented_connect_packet(game::ControllerIndex_t controllerIndex,
                                    const game::net::netsrc_t sock,
                                    const game::net::netadr_t *adr,
                                    const char *data, const int length) {

  const std::string connect_data =
      serialize_connect_data(controllerIndex, *adr, data, length);
  game::fragment_handler::fragment_data(
      connect_data.data(), connect_data.size(),
      [&](const utils::byte_buffer &buffer) {
        utils::byte_buffer packet_buffer{};
        packet_buffer.write("connect ");
        packet_buffer.write(buffer);

        const std::string &fragment_packet = packet_buffer.get_buffer();

        game::net::NET_OutOfBandData(sock, adr, fragment_packet.data(),
                                     static_cast<int>(fragment_packet.size()));
      });
  return true;
}

void distribute_player_xuid(const game::net::netadr_t &target,
                            const game::ClientNum_t player_index,
                            const game::XUID xuid) {
  if (game::validate(player_index)) {
    utils::byte_buffer buffer{};
    buffer.write(player_index);
    buffer.write(xuid);

    const game::XUID local_xuid1 = get_guid(game::CONTROLLER_INDEX_0);
    const game::XUID local_xuid2 = get_guid(game::CONTROLLER_INDEX_1);

    game::foreach_connected_client(
        [&](const game::sv::client_s &client, const game::ClientNum_t index) {
          const game::XUID client_xuid = client.get_xuid();
          if (client_xuid != local_xuid1 && client_xuid != local_xuid2) {
            if (client.address.type != game::net::netadrtype_t::BOT) {
              network::send(client.address, "playerXuid", buffer.get_buffer());
            }

            if (index != player_index &&
                target.type != game::net::netadrtype_t::BOT) {
              utils::byte_buffer current_buffer{};
              current_buffer.write(static_cast<uint32_t>(index));
              current_buffer.write(client_xuid);

              network::send(target, "playerXuid", current_buffer.get_buffer());
            }
          }
        });
  }
}

// The game draws a bot's default emblem from its XUID and keeps it per XUID,
// and every bot that takes a slot gets that slot's XUID. Redraw it, or a bot
// can keep the unfinished emblem of the one that left and show it as loading.
void refresh_bot_emblem(const game::XUID xuid) {
  if ((xuid & 0xFFFFFFFFFFFFFF00) != 0xFFFFFFFFFFFFFF00) {
    return;
  }

  scheduler::once(
      [xuid] {
        const game::sys::ScopedCriticalSection lock(
            game::sys::CriticalSection::PCACHE,
            game::sys::ScopedCriticalSection::ScopedCriticalSectionType::
                NORMAL);
        game::pcache::PCache_InvalidatePlayerEmblem(
            game::CONTROLLER_INDEX_FIRST, xuid);
      },
      scheduler::pipeline::main);
}

void handle_new_player(const game::net::netadr_t &target) {
  const command::params_sv params{};

  if (params.size() > 1) {
    const utils::info_string info_string(params[1]);
    game::XUID xuid = strtoull(info_string.get("xuid").data(), nullptr, 16);

    game::ClientNum_t player_index = game::CLIENT_INDEX_COUNT;
    game::first_connected_client([&player_index, &target,
                                  &xuid](game::sv::client_s &client,
                                         const game::ClientNum_t index) {
      // SV_UserinfoChanged has already set a player's XUID from their
      // userinfo. Bots share one XUID, so only take a bot that has none yet
      const game::XUID client_xuid = client.get_xuid();
      if (network::are_addresses_equal(client.address, target) &&
          (client_xuid == 0 || (target.type != game::net::netadrtype_t::BOT &&
                                client_xuid == xuid))) {
        // Every bot connects with the same XUID. Clients read its low byte
        // as the bot's slot to pick its default emblem and calling card,
        // which the engine only adds in its session info
        if (client.address.type == game::net::netadrtype_t::BOT) {
          xuid |= static_cast<game::XUID>(index);
        }
        client.set_xuid(xuid);
        if (game::is_client()) {
          refresh_bot_emblem(xuid);
        }
        if (game::valid_engine_ptr(client.gentity) &&
            game::valid_engine_ptr(client.gentity->client)) {
          client.gentity->client->sess.cs.xuid = xuid;
        }
        player_index = index;
        return true;
      }
      return false;
    });

    distribute_player_xuid(target, player_index, xuid);
  }
}

inline bool is_invalid_char(const int c) {
  return c == '%' || c == '~' || c < 32 || c > 126;
}

constexpr std::chrono::minutes CHALLENGE_WINDOW{5};

// Made from the player's address, so nothing is kept for a challenge that is
// never signed. A list of them could be filled up from made-up addresses
std::string make_challenge(const game::net::netadr_t &address,
                           const int64_t window) {
  static const std::string secret = [] {
    std::string bytes(32, '\0');
    utils::cryptography::random::get_data(bytes.data(), bytes.size());
    return bytes;
  }();

  // Local players on one PC share the challenge the first of them asked for,
  // so only the address they have in common goes in
  std::string data = secret;
  data.append(reinterpret_cast<const char *>(&address.addr),
              sizeof(address.addr));
  data.append(reinterpret_cast<const char *>(&address.port),
              sizeof(address.port));
  data.append(reinterpret_cast<const char *>(&window), sizeof(window));
  return utils::cryptography::sha256::compute(data);
}

int64_t challenge_window() {
  return std::chrono::duration_cast<std::chrono::minutes>(
             std::chrono::steady_clock::now().time_since_epoch())
             .count() /
         CHALLENGE_WINDOW.count();
}

// Whether the key belongs to a player of this PC
bool is_own_key(const utils::cryptography::ecc::key &key) {
  return game::is_client() &&
         (key.get_hash() == get_client_guid(game::CONTROLLER_INDEX_0) ||
          key.get_hash() == get_client_guid(game::CONTROLLER_INDEX_1));
}

// The challenges a player at this address may have signed
std::vector<std::string>
find_challenges(const game::net::netadr_t &target,
                const utils::cryptography::ecc::key &key) {
  // Our own player joining a game we run, which includes the one behind the
  // main menu. The packets stay inside this process, so the challenge we send
  // over the network never reaches them. Check what they signed instead. Only
  // this PC's keys may do that, so it's no use to anyone else even if they
  // could fake the address.
  if (target.type == game::net::netadrtype_t::LOOPBACK) {
    if (!is_own_key(key)) {
      return {};
    }
    const std::scoped_lock lock(latest_challenge_mutex);
    return {std::string(reinterpret_cast<const char *>(latest_challenge),
                        CHALLENGE_LENGTH)};
  }

  // One handed out just before the window moved on is still good
  const int64_t window = challenge_window();
  return {make_challenge(target, window), make_challenge(target, window - 1)};
}

void send_challenge(const game::net::netadr_t &addr,
                    [[maybe_unused]] const network::data_view & /*unused*/,
                    [[maybe_unused]] game::LocalClientNum_t localClientNum) {
  // The sender's address is easily faked, so without a limit our answers could
  // be used to flood someone else
  static utils::rate_limiter limiter{2.0, 10.0};
  if (!game::server_running() ||
      (network::is_ip_address(addr) && !limiter.allow(addr.addr))) {
    return;
  }

  constexpr char CHALLENGE_RESPONSE_COMMAND_PREFIX[] = {
      '\xFF', '\xFF', '\xFF', '\xFF', 'g', 'e', 't', 'C', 'h',
      'a',    'l',    'l',    'e',    'n', 'g', 'e', 'R', 'e',
      's',    'p',    'o',    'n',    's', 'e', ' '};

  const std::string challenge = make_challenge(addr, challenge_window());

  std::string response(CHALLENGE_RESPONSE_COMMAND_PREFIX,
                       std::size(CHALLENGE_RESPONSE_COMMAND_PREFIX));
  response.append(challenge);
  // Clients that don't know about hardware IDs only read the challenge
  response.append(bans::get_offer());

#ifndef NDEBUG
  const std::string hex_challenge_resp =
      utils::string::hexdump(response.data(), response.size());
  game::net::netadr_str_t addr_buf = {0};
  game::trace("[Auth][Challenge] sending challenge to {}: \"{}\"",
              addr.toString(addr_buf).buf, hex_challenge_resp.c_str());
#endif

  network::send_data(addr, response);
}

// The player ID from a player's userinfo, or nothing if the game could read
// another one from it than we do
std::optional<game::XUID> read_xuid(const char *userinfo) {
  const std::optional<std::string> text =
      utils::info_string::find_only(userinfo, "xuid");
  if (!text || text->empty() || text->size() > 16) {
    return std::nullopt;
  }

  game::XUID xuid = 0;
  const char *end = text->data() + text->size();
  const auto [ptr, error] = std::from_chars(text->data(), end, xuid, 16);
  return error == std::errc{} && ptr == end ? std::optional(xuid)
                                            : std::nullopt;
}

// The ID each player proved with their key when they joined
struct proven_player {
  game::net::netadr_t address{};
  game::XUID xuid{};
};
using proven_players = std::array<proven_player, game::CLIENT_INDEX_COUNT>;
utils::concurrency::container<proven_players> proven_xuids{};

// The game reads the ID from the userinfo by itself. Whatever it made of it,
// nobody stays with an ID they didn't prove. Local players on one PC share an
// address, so the others there keep the ones they proved earlier
bool check_connected_xuids(const game::net::netadr_t &target,
                           const game::XUID xuid) {
  std::vector<game::sv::client_s *> unproven{};
  proven_xuids.access([&](proven_players &players) {
    game::foreach_connected_client(
        [&](game::sv::client_s &client, const game::ClientNum_t index) {
          if (client.address.type == game::net::netadrtype_t::BOT ||
              !network::are_addresses_equal(client.address, target)) {
            return;
          }

          const game::XUID client_xuid = client.get_xuid();
          proven_player &proven = players[static_cast<size_t>(index)];
          if (client_xuid == xuid || client_xuid == 0) {
            proven = {.address = target, .xuid = xuid};
          } else if (proven.xuid != client_xuid ||
                     !network::are_addresses_equal(proven.address, target)) {
            unproven.push_back(&client);
          }
        });
  });

  // Not under the lock, as dropping a player forgets their ID
  for (game::sv::client_s *client : unproven) {
    printf("[ Auth ] Dropping a player whose ID %llX isn't theirs\n",
           client->get_xuid());
    game::sv::SV_DropClient(client, "EXE_DISCONNECTED", true, true);
  }
  return unproven.empty();
}

void keep_proven_xuid(game::sv::client_s *client) {
  const game::ClientNum_t index = sv::get_client_num(client);
  if (!game::validate(index) ||
      client->state == game::net::clientState_t::FREE ||
      client->address.type == game::net::netadrtype_t::BOT) {
    return;
  }

  const proven_player proven = proven_xuids.access<proven_player>(
      [index](const proven_players &players) {
        return players[static_cast<size_t>(index)];
      });
  if (proven.xuid == 0 || client->get_xuid() == proven.xuid ||
      !network::are_addresses_equal(client->address, proven.address)) {
    return;
  }

  client->set_xuid(proven.xuid);
  if (game::valid_engine_ptr(client->gentity) &&
      game::valid_engine_ptr(client->gentity->client)) {
    client->gentity->client->sess.cs.xuid = proven.xuid;
  }
}

void forget_proven_xuid(game::sv::client_s *client, const char *) {
  const game::ClientNum_t index = sv::get_client_num(client);
  if (game::validate(index)) {
    proven_xuids.access([index](proven_players &players) {
      players[static_cast<size_t>(index)] = {};
    });
  }
}

enum join_proof_mode : int32_t {
  PROOF_OFF = 0,
  // From players who sent one before, so older clients can still join
  PROOF_ONCE_SENT = 1,
  PROOF_REQUIRE = 2
};
game::EngineDependentDvar sv_join_proof;

join_proof_mode get_join_proof_mode() {
  return sv_join_proof ? static_cast<join_proof_mode>(sv_join_proof.get_int())
                       : PROOF_ONCE_SENT;
}

constexpr const char *JOIN_PROOFS_FILE = "boiii_players/user/join_proofs.txt";
constexpr size_t MAX_JOIN_PROOF_PLAYERS = 100000;

// The players whose client says which server it is joining. One of them who
// shows up without saying so was sent here by a server that passed their
// answer on, with that part left off
class join_proof_players {
public:
  bool contains(const game::XUID xuid) {
    const std::scoped_lock lock(this->mutex_);
    this->load();
    return this->players_.contains(xuid);
  }

  void add(const game::XUID xuid) {
    const std::scoped_lock lock(this->mutex_);
    this->load();
    if (this->players_.size() >= MAX_JOIN_PROOF_PLAYERS ||
        !this->players_.insert(xuid).second) {
      return;
    }
    utils::io::write_file(JOIN_PROOFS_FILE, std::format("{:x}\n", xuid), true);
  }

private:
  std::mutex mutex_;
  bool loaded_{};
  std::unordered_set<game::XUID> players_;

  void load() {
    if (std::exchange(this->loaded_, true)) {
      return;
    }
    std::string data{};
    if (!utils::io::read_file(JOIN_PROOFS_FILE, &data)) {
      return;
    }
    for (const std::string &line : utils::string::split(data, '\n')) {
      game::XUID xuid = 0;
      const char *end = line.data() + line.size();
      const auto [ptr, error] = std::from_chars(line.data(), end, xuid, 16);
      if (error == std::errc{} && ptr == end && xuid != 0 &&
          this->players_.size() < MAX_JOIN_PROOF_PLAYERS) {
        this->players_.insert(xuid);
      }
    }
  }
};
join_proof_players join_proof_senders;

struct join_proof {
  std::string server_ip;
  std::string signature;
};

// Why the player can't join. Empty if they can
std::string check_join_proof(const game::net::netadr_t &target,
                             const utils::cryptography::ecc::key &key,
                             const game::XUID xuid,
                             const std::string_view challenge,
                             const std::optional<join_proof> &proof) {
  const join_proof_mode mode = get_join_proof_mode();
  // Nobody else can have a packet come from inside this process
  if (mode == PROOF_OFF || !network::is_ip_address(target)) {
    return {};
  }

  if (!proof) {
    if (mode == PROOF_REQUIRE || join_proof_senders.contains(xuid)) {
      return "This server needs a newer client. Update " BRAND_NAME " to join";
    }
    return {};
  }

  if (!utils::cryptography::ecc::verify_message(
          key, join_message(challenge, proof->server_ip), proof->signature)) {
    return "Bad signature";
  }

  game::net::netadr_t joined = target;
  in_addr parsed{};
  if (proof->server_ip.size() > 15 ||
      inet_pton(AF_INET, proof->server_ip.c_str(), &parsed) != 1) {
    return "Bad signature";
  }
  joined.addr = parsed.s_addr;
  if (own_address::check(joined) == own_address::verdict::not_ours) {
    printf("[ Auth ] Refused %llx, who joined %s and was passed on to us. If "
           "that is this server's address, add it to sv_publicAddress\n",
           xuid, proof->server_ip.c_str());
    return "You joined another server, and it sent you on to this one without "
           "asking. Join this one from the server list instead";
  }

  join_proof_senders.add(xuid);
  return {};
}

bool is_connected(const game::net::netadr_t &target) {
  bool connected = false;
  game::foreach_connected_client([&](const game::sv::client_s &client) {
    connected |= network::are_addresses_equal(client.address, target);
  });
  return connected;
}

void dispatch_connect_packet(const game::net::netadr_t &target,
                             const std::string &data,
                             game::LocalClientNum_t client_num) {
  // Checking a signature is slow, and anyone can send one
  static utils::rate_limiter limiter{0.5, 6.0};
  if (network::is_ip_address(target) && !limiter.allow(target.addr)) {
    return;
  }

  utils::byte_buffer buffer(data);

  utils::cryptography::ecc::key key{};
  std::string key_ser = buffer.read_string();
  std::string signature_serialized_str = buffer.read_string();
  key.deserialize(&key_ser);

  const std::vector<std::string> challenges = find_challenges(target, key);
  const auto challenge =
      std::ranges::find_if(challenges, [&](const std::string &candidate) {
        return utils::cryptography::ecc::verify_message(
            key, candidate, signature_serialized_str);
      });
  if (challenge == challenges.end()) {
    network::send(target, "error", "Bad signature");
    return;
  }

  const profile_infos::profile_info info(buffer);

  const std::string connect_data = buffer.read_string();
  const std::optional<std::string> hardware_id =
      buffer.get_remaining_size() > 0
          ? bans::open_hardware_id(buffer.read_string())
          : std::nullopt;
  std::optional<join_proof> proof{};
  if (buffer.get_remaining_size() > 0) {
    std::string server_ip = buffer.read_string();
    proof = join_proof{std::move(server_ip), buffer.read_string()};
  }
  const std::string password_proof =
      buffer.get_remaining_size() > 0 ? buffer.read_string() : std::string{};
  const command::params_sv params(connect_data);

  if (params.size() < 2) {
    return;
  }

  const std::unique_lock<std::recursive_mutex> _ =
      profile_infos::acquire_profile_lock();

  const std::optional<game::XUID> claimed_xuid = read_xuid(params[1]);
  const game::XUID xuid = claimed_xuid.value_or(0);
  if (!claimed_xuid || xuid != key.get_hash()) {
    network::send(target, "error", "Bad XUID");
    return;
  }

  const std::string proof_refusal =
      check_join_proof(target, key, xuid, *challenge, proof);
  if (!proof_refusal.empty()) {
    network::send(target, "error", proof_refusal);
    return;
  }

  // Our own players, whose packets stay inside this process, need no password
  if (network::is_ip_address(target) &&
      !network_password::is_right_proof(*challenge, password_proof)) {
    network::send(target, "error",
                  password_proof.empty()
                      ? "This server needs a network password. Set "
                        "net_password, and update " BRAND_NAME " if that "
                        "doesn't help"
                      : "Network password mismatch.");
    return;
  }

  // Read like the ID, so the game can't find another name than the one checked
  const std::string name =
      utils::info_string::find_only(params[1], "name").value_or("");

  if (name.empty() || std::ranges::any_of(name, is_invalid_char)) {
    network::send(target, "error", "Bad name");
    return;
  }

  const std::string refusal = bans::get_refusal(xuid, hardware_id);
  if (!refusal.empty()) {
    network::send(target, "error", refusal);
    return;
  }
  bans::remember_player(xuid, hardware_id);

  // The game looks for the profile while it lets the player in
  profile_infos::add_profile_info(xuid, info);

  game::sv::SV_DirectConnect(target);
  // Only a player the game let in gets everyone's profiles, and has theirs
  // sent to everyone. It also refuses for a wrong password or a full server
  if (!is_connected(target)) {
    return;
  }
  profile_infos::distribute_profile_info(target, xuid, info);
  if (check_connected_xuids(target, xuid)) {
    handle_new_player(target);
  }
}

void handle_connect_packet_fragment(const game::net::netadr_t &target,
                                    const network::data_view &data,
                                    game::LocalClientNum_t client_num) {
  if (game::server_running()) {
    utils::byte_buffer buffer(data);

    std::string final_packet{};
    if (game::fragment_handler::handle(target, buffer, final_packet)) {
      scheduler::once(
          [t = target, p = std::move(final_packet), client_num = client_num] {
            // Anyone can send this packet, and reading a malformed one throws
            try {
              dispatch_connect_packet(t, p, client_num);
            } catch (const std::exception &) {
              network::send(t, "error", "Bad connect data");
            }
          },
          scheduler::pipeline::server);
    }
  }
}

void handle_player_xuid_packet(const game::net::netadr_t &target,
                               const network::data_view &data,
                               game::LocalClientNum_t client_num) {
  if (!game::server_running() && party::is_host(target)) {
    utils::byte_buffer buffer(data);

    const game::ClientNum_t client_num = buffer.read<game::ClientNum_t>();
    const game::XUID xuid = buffer.read<game::XUID>();

    {
      std::scoped_lock lock(client_xuids_mutex);
      if (game::validate(client_num)) {
        client_xuids[client_num] = xuid;
      }
    }

    refresh_bot_emblem(xuid);
  }
}

void direct_connect_bots_stub(const game::net::netadr_t address) {
  game::sv::SV_DirectConnect(address);
  handle_new_player(address);
}

alwaysinline const game::LocalClientPool<game::XUID> &client_guids() {
  static const game::LocalClientPool<game::XUID> guids = {
      get_key(game::CONTROLLER_INDEX_0).get_hash(),
      get_key(game::CONTROLLER_INDEX_1).get_hash()};

  return guids;
}

alwaysinline const game::LocalClientPool<game::XUID> &server_guids() {
  static const game::XUID id =
      0x110000100000000 |
      (::utils::cryptography::random::get_integer() & ~0x80000000);
  static const game::LocalClientPool<game::XUID> guids = {id, id};

  return guids;
}

const utils::cryptography::ecc::key &get_client_key() {
  static const utils::cryptography::ecc::key key =
      get_key(game::CONTROLLER_INDEX_0);
  return key;
}

game::XUID get_client_guid(game::ControllerIndex_t controllerIndex) {
  return client_guids()[game::validate(controllerIndex)
                            ? controllerIndex
                            : game::CONTROLLER_INDEX_0];
}

game::XUID get_guid(game::ControllerIndex_t controllerIndex) {
  static const game::LocalClientPool<game::XUID> &guids =
      game::is_client() ? client_guids() : server_guids();

  return guids[game::validate(controllerIndex) ? controllerIndex
                                               : game::CONTROLLER_INDEX_0];
}

game::XUID get_guid(const game::ClientNum_t client_num) {
  if (game::validate(client_num)) {
    if (game::server_running()) {
      game::XUID xuid = 0;

      if (game::access_connected_client(
              client_num, [&xuid](const game::sv::client_s &client) {
                xuid = client.get_xuid();
              })) {
        return xuid;
      }
    } else {
      std::scoped_lock lock(client_xuids_mutex);
      return client_xuids[client_num];
    }
  }

  return 0;
}

void clear_stored_guids() {
  std::scoped_lock lock(client_xuids_mutex);
  for (game::XUID &xuid : client_xuids) {
    xuid = 0;
  }
}

void clear_stored_challenge() {
  std::scoped_lock lock(latest_challenge_mutex);
  if (game::cg::clientUIActives->actives[0].connectionState !=
      game::connstate_t::CHALLENGING) {
    memset(latest_challenge, 0, CHALLENGE_LENGTH);
  }
}

utils::hook::detour LiveUser_UserGetXuid_hook;
bool LiveUser_UserGetXuid_stub(int64_t controllerIndex, game::XUID *xuid) {
  *xuid = get_guid(static_cast<game::ControllerIndex_t>(controllerIndex));
  return true;
}

utils::hook::detour CL_DisconnectPacket_hook;
void CL_DisconnectPacket_ClearStoredChallenge(
    game::LocalClientNum_t localClientNum, game::net::netadr_t *from,
    const char *reason) {
  if (localClientNum == game::LOCAL_CLIENT_0) {
    clear_stored_challenge();
  }
  CL_DisconnectPacket_hook.invoke(localClientNum, from, reason);
}
utils::hook::detour CL_Disconnect_hook;
void CL_Disconnect_ClearStoredChallenge(game::LocalClientNum_t localClientNum,
                                        bool deactivateClient) {
  if (localClientNum == game::LOCAL_CLIENT_0) {
    clear_stored_challenge();
  }
  CL_Disconnect_hook.invoke(localClientNum, deactivateClient);
}

utils::hook::detour LiveUser_GetXuid_hook;

struct component final : generic_component {
  DEFINE_COMPONENT_NAME("auth");

  void post_unpack() override {
    // Skip connect handler
    utils::hook::set<uint8_t>(game::select(0x1421F73CA, 0x14053714A), 0xEB);
    network::on("connect", handle_connect_packet_fragment);
    network::on("playerXuid", handle_player_xuid_packet);
    network::on("getChallengeResponse", set_challenge);
    network::on("getchallenge", send_challenge);
    sv::on_removeclient(forget_proven_xuid);

    // Intercept SV_DirectConnect in SV_AddTestClient
    utils::hook::call(game::select(0x1421EC58C, 0x14052E582),
                      direct_connect_bots_stub);

    scheduler::once(
        [] {
          password = game::register_dvar_string(
              "password", "", game::dvarFlags_e::USERINFO, "password");
          sv_join_proof = game::register_dvar_int(
              "sv_joinProof", PROOF_ONCE_SENT, PROOF_OFF, PROOF_REQUIRE,
              game::dvarFlags_e::NONE,
              "Whether players must show that this is the server they meant "
              "to join. 0: never, 1: players whose client did so before, 2: "
              "everyone, which keeps older clients out");
        },
        scheduler::pipeline::main);

    // Patch steam id bit check
    std::vector<std::pair<uintptr_t, uintptr_t>> patches{};
    const auto p = [&patches](const uintptr_t a, const uintptr_t b) {
      patches.emplace_back(a, b);
    };

    if (game::is_server()) {
      p(0x1404747C6_g, 0x140474806_g);
      p(0x140474A24_g, 0x140474A68_g);
      p(0x140474A85_g, 0x140474AC6_g);
      p(0x140457ED0_g, 0x140457F26_g);
      p(0x140473DD8_g, 0x140473E19_g);
      p(0x1404743D5_g, 0x140474423_g);
      p(0x1404744FD_g, 0x140474553_g);
      p(0x14047462D_g, 0x140474677_g);
      p(0x140475057_g, 0x14047509F_g); // ?
      p(0x140475672_g, 0x1404756B5_g);
      p(0x140477322_g, 0x140477365_g); // ?

      // Dedicated servers leave this name empty, so every server hashed it
      // into the same XUID and lobby joins collided when switching servers
      utils::string::copy(*game::live::user::s_serverXuidName,
                          utils::string::va("%llX", get_guid()));
    } else {
      p(game::live::metplayer::LiveMetPlayer_AddRecent.offset(0xFD),
        game::live::metplayer::LiveMetPlayer_AddRecent.offset(0x14B));
      p(game::live::steam::lobby::LiveSteam_Lobby_RequestJoin.offset(0x16),
        game::live::steam::lobby::LiveSteam_Lobby_RequestJoin.offset(0x56));
      p(game::live::steam::lobby::LiveSteamLobby_Pump.offset(0x7D),
        game::live::steam::lobby::LiveSteamLobby_Pump.offset(0xC2));
      p(game::live::steam::lobby::LiveSteamLobby_GameLobbyJoinRequested_Handle
            .offset(0x85),
        game::live::steam::lobby::LiveSteamLobby_GameLobbyJoinRequested_Handle
            .offset(0xC6));
      // XUID_Valid
      p(game::XUID_Valid.offset(0x0), game::XUID_Valid.offset(0x56));
      p(game::live::steam::friends::LiveSteam_Friend_AddByID.offset(0x28),
        game::live::steam::friends::LiveSteam_Friend_AddByID.offset(0x69));
      p(game::live::steam::friends::overlay::
            LiveSteam_Friend_Overlay_ShowFriendByID.offset(0x28),
        game::live::steam::friends::overlay::
            LiveSteam_Friend_Overlay_ShowFriendByID.offset(0x69));
      p(game::live::steam::lobby::LiveSteamLobby_GetLobbyData_WithCallback
            .offset(0x65),
        game::live::steam::lobby::LiveSteamLobby_GetLobbyData_WithCallback
            .offset(0xB3));
      p(game::live::steam::lobby::
            LiveSteamLobby_GetLobbyDataByIndex_WithCallback.offset(0x6D),
        game::live::steam::lobby::
            LiveSteamLobby_GetLobbyDataByIndex_WithCallback.offset(0xC3));
      p(game::live::steam::lobby::LiveSteamLobby_GetLobbyDataCount_WithCallback
            .offset(0x5D),
        game::live::steam::lobby::LiveSteamLobby_GetLobbyDataCount_WithCallback
            .offset(0xA7));

      p(game::live::steam::auth::LiveSteamAuth_Pump.offset(0x2A),
        game::live::steam::auth::LiveSteamAuth_Pump.offset(0x3A));
      p(game::live::steam::auth::LiveSteamAuth_Pump.offset(0x41),
        game::live::steam::auth::LiveSteamAuth_Pump.offset(0x73));

      p(game::live::steam::lobby::LiveSteamLobby_GetAndValidateID.offset(0x27),
        game::live::steam::lobby::LiveSteamLobby_GetAndValidateID.offset(0x37));
      p(game::live::steam::lobby::LiveSteamLobby_GetAndValidateID.offset(0x3E),
        game::live::steam::lobby::LiveSteamLobby_GetAndValidateID.offset(0x6F));

      p(game::live::steam::server::LiveSteamServer_GetAuthDataById.offset(0x37),
        game::live::steam::server::LiveSteamServer_GetAuthDataById.offset(
            0x7F));
      p(game::live::steam::server::LiveSteamServer_EndAllClientAuthSessions
            .offset(0x42),
        game::live::steam::server::LiveSteamServer_EndAllClientAuthSessions
            .offset(0x85));
      p(game::live::steam::server::
            LiveSteamServer_SteamServersDisconnected_Handle.offset(0x42),
        game::live::steam::server::
            LiveSteamServer_SteamServersDisconnected_Handle.offset(0x85));

      LiveUser_UserGetXuid_hook.create(
          game::live::user::LiveUser_UserGetXuid.get(),
          LiveUser_UserGetXuid_stub);
      LiveUser_GetXuid_hook.create(game::live::user::LiveUser_GetXuid.get(),
                                   get_guid);
      CL_DisconnectPacket_hook.create(game::cl::CL_DisconnectPacket.get(),
                                      CL_DisconnectPacket_ClearStoredChallenge);
      CL_Disconnect_hook.create(game::cl::CL_Disconnect.get(),
                                CL_Disconnect_ClearStoredChallenge);
    }

    for (const std::pair<uintptr_t, uintptr_t> &patch : patches) {
      utils::hook::jump(patch.first, patch.second);
    }

    command::add("localXuid", [](const command::params &params) {
      game::ControllerIndex_t controller_index =
          game::ControllerIndex_t::CONTROLLER_INDEX_0;
      if (params.size() > 1) {
        const std::optional<int32_t> parse_result = try_parse_int(params[1]);
        if (parse_result.has_value()) {
          const game::ControllerIndex_t parsed =
              static_cast<game::ControllerIndex_t>(parse_result.value());
          if (game::validate(parsed)) {
            controller_index = parsed;
          }
        }
      }

      game::com::Com_Printf(game::consoleChannel_e::CHANNEL_DONT_FILTER,
                            game::consoleLabel_e::DEFAULT, "%016X\n",
                            get_guid(controller_index));
    });

    command::add("lobbyXuids", []() {
      for (game::ClientNum_t i = game::ClientNum_t::CLIENT_INDEX_FIRST;
           i < game::CLIENT_INDEX_COUNT; ++i) {
        const game::XUID xuid = get_guid(i);
        if (xuid != 0) {
          game::com::Com_Printf(game::consoleChannel_e::CHANNEL_DONT_FILTER,
                                game::consoleLabel_e::DEFAULT, "%llu. %016X\n",
                                i, xuid);
        }
      }
    });
  }
};
} // namespace auth

REGISTER_COMPONENT(auth::component)
