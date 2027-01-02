#include <std_include.hpp>

#include "game/impl/ugc/ugc.hpp"
#include "loader/component_loader.hpp"

#include "game/utils.hpp"

#include "auth.hpp"
#include "friends.hpp"
#include "getinfo.hpp"
#include "nat.hpp"
#include "network.hpp"
#include "own_address.hpp"
#include "party.hpp"
#include "profile_infos.hpp"
#include "scheduler.hpp"
#include "server_list.hpp"
#include "toast.hpp"
#include "upnp.hpp"
#include "workshop/join_content.hpp"
#include "workshop/workshop.hpp"

#include <friends/party_proof.hpp>
#include <utils/cryptography.hpp>
#include <utils/hook.hpp>
#include <utils/rate_limiter.hpp>
#include <utils/string.hpp>

#include <sstream>

namespace nat {
namespace {
constexpr std::chrono::seconds REGISTER_INTERVAL = 5s;
constexpr std::chrono::seconds JOIN_TIMEOUT = 12s;
constexpr size_t MAX_CANDIDATES = 16;
// Marks a party that is only on the lists that keep its address private. The
// others never see these tokens
constexpr std::string_view PRIVATE_TOKEN_PREFIX = "ob-";
// Sent instead of a token to a friend who wants to follow us into someone
// else's match. Only that host can let them in
constexpr std::string_view HOST_ID_PREFIX = "id-";
// Tells a private list that we can prove our ID, and that we warn before
// joining a player who didn't prove theirs
constexpr std::string_view KNOWS_PROOF = "proof";
// The version of a private list's replies about a player who proved their ID
constexpr std::string_view PROVEN_VERSION = "2";

bool open_to_friends{};
bool registration_confirmed{};
bool identity_warning_shown{};
std::string hosting_token;
std::string party_nonce;
// What each friend proved their ID with for the current nonce
std::unordered_map<game::XUID, party_proof::proof> checked_proofs;
std::string reflected_endpoint;

struct join_attempt {
  bool active{};
  bool retried{};
  uint64_t friend_id{};
  std::string token;
  std::string fallback;
  std::vector<game::net::netadr_t> candidates;
  std::vector<game::net::netadr_t> rejected_by;
  std::chrono::steady_clock::time_point expires;
  std::chrono::steady_clock::time_point next_rendezvous;
};

struct host_probe {
  std::string token;
  game::net::netadr_t candidate{};
  std::chrono::steady_clock::time_point expires;
};

join_attempt joining;
std::vector<host_probe> host_probes;

struct joined_match {
  std::string token;
  game::XUID friend_id{};
  game::net::netadr_t host{};
};

std::optional<joined_match> joined;

struct lobby_request {
  bool active{};
  std::string token;
  game::net::netadr_t host{};
  std::chrono::steady_clock::time_point expires;
  std::function<void()> fallback;
};

lobby_request lobby_joining;
std::function<void()> game_join_fallback;
std::optional<game::net::netadr_t> server_lobby;
std::optional<std::pair<game::net::netadr_t, game::XUID>> game_lobby_host;
// The host of the party or match lobby we joined. Only they take us along
std::optional<game::net::netadr_t> lobby_leader;

// Anyone can ask to join, from any address they like to claim
constexpr size_t MAX_ASKING_PEERS = 128;
constexpr size_t MAX_ASKING_PEERS_PER_IP = 4;

struct lobby_peer {
  game::net::netadr_t endpoint{};
  // They asked to join us, which says nothing about who they are
  bool asked{};
  // The game has looked up their address, as it does for a lobby's members
  bool used{};
  uint64_t order{};
};

std::mutex peers_mutex;
typedef std::unordered_map<std::string, lobby_peer> lobbyPeerMap_t;
lobbyPeerMap_t lobby_peers;
uint64_t next_peer_order{};
utils::hook::detour dw_common_addr_to_netadr_hook;
utils::hook::detour dw_get_connection_status_hook;
utils::hook::detour send_join_response_hook;

struct lookup_state {
  friend_lookup::lookup lookup;
  lookup_callback done;
};

std::mutex lookup_mutex;
typedef std::unordered_map<std::string, lookup_state> lookupMap_t;
static lookupMap_t lookup_requests;

void finish_lookup(const std::string &request) {
  lookup_callback done;
  std::vector<friend_presence> results;
  {
    std::scoped_lock lock(lookup_mutex);
    const lookupMap_t::iterator found = lookup_requests.find(request);
    if (found == lookup_requests.end())
      return;
    results = found->second.lookup.get_results();
    done = std::move(found->second.done);
    lookup_requests.erase(found);
  }
  if (done)
    done(std::move(results));
}

std::string payload_string(const network::data_view &data) {
  return {reinterpret_cast<const char *>(data.data()), data.size()};
}

std::vector<std::string> fields(const std::string &value) {
  std::istringstream input(value);
  std::vector<std::string> result;
  for (std::string field; input >> field;)
    result.emplace_back(std::move(field));
  return result;
}

bool valid_token(const std::string &token) {
  if (token.size() < 8 || token.size() > 64)
    return false;

  return std::all_of(token.begin(), token.end(), [](const unsigned char c) {
    return std::isalnum(c) || c == '-' || c == '_';
  });
}

std::string new_token() {
  uint64_t value{};
  utils::cryptography::random::get_data(&value, sizeof(value));
  return std::format("{:016x}", value);
}

uint16_t local_port() {
  const uint16_t port = party::get_local_port();
  return port >= 1024 ? port : 3074;
}

std::string local_endpoint() {
  static const std::string local_ip = [] {
    const SOCKET socket_handle = socket(AF_INET, SOCK_DGRAM, IPPROTO_UDP);
    if (socket_handle == INVALID_SOCKET)
      return std::string{};

    sockaddr_in route{};
    route.sin_family = AF_INET;
    route.sin_port = htons(53);
    inet_pton(AF_INET, "1.1.1.1", &route.sin_addr);

    std::string result;
    if (connect(socket_handle, reinterpret_cast<sockaddr *>(&route),
                sizeof(route)) == 0) {
      sockaddr_in local{};
      int size = sizeof(local);
      if (getsockname(socket_handle, reinterpret_cast<sockaddr *>(&local),
                      &size) == 0) {
        char ip[INET_ADDRSTRLEN]{};
        if (inet_ntop(AF_INET, &local.sin_addr, ip, sizeof(ip)))
          result = ip;
      }
    }
    closesocket(socket_handle);
    return result;
  }();

  return local_ip.empty()
             ? std::string{}
             : utils::string::va("%s:%hu", local_ip.c_str(), local_port());
}

std::vector<game::net::netadr_t> masters_for(const std::string &token) {
  return token.starts_with(PRIVATE_TOKEN_PREFIX)
             ? server_list::get_private_masters()
             : server_list::get_master_servers();
}

void send_rendezvous(const std::vector<game::net::netadr_t> &masters,
                     const std::string &command, const std::string &token) {
  if (masters.empty())
    return;

  std::string message = token;
  if (const std::string local = local_endpoint(); !local.empty())
    message.append(" ").append(local);
  for (const game::net::netadr_t &master : masters)
    network::send(master, command, message);
}

void send_friend_publish() {
  const game::XUID friend_code = auth::get_guid();
  if (!friend_code) {
    if (!identity_warning_shown) {
      identity_warning_shown = true;
      toast::error("Friends unavailable",
                   "Oh-Boiii Friend Code could not be generated.");
    }
    return;
  }
  // The shared lists give a party's token and address to anyone who asks, so
  // they only hear that we're online
  const std::string shared_payload = std::format("1 {} -", friend_code);
  for (const game::net::netadr_t &master : server_list::get_shared_masters())
    network::send(master, "friendPublish", shared_payload);
  const std::string payload =
      std::format("2 {} {} {}", friend_code,
                  party_nonce.empty() ? "-" : party_nonce, KNOWS_PROOF);
  for (const game::net::netadr_t &master : server_list::get_private_masters())
    network::send(master, "friendPublish", payload);
}

void add_join_candidate(const std::string &text) {
  if (joining.candidates.size() >= MAX_CANDIDATES)
    return;

  const game::net::netadr_t candidate = network::address_from_string(text);
  if (!network::is_connectable_address(candidate))
    return;

  const bool duplicate =
      std::any_of(joining.candidates.begin(), joining.candidates.end(),
                  [&candidate](const game::net::netadr_t &existing) {
                    return network::are_addresses_equal(existing, candidate);
                  });
  if (!duplicate)
    joining.candidates.push_back(candidate);
}

std::string to_hex(const void *data, const size_t size) {
  std::string result;
  for (size_t i = 0; i < size; ++i)
    result += std::format("{:02x}", static_cast<const uint8_t *>(data)[i]);
  return result;
}

bool from_hex(const std::string &text, void *out, const size_t size) {
  if (text.size() != size * 2)
    return false;
  uint8_t *bytes = static_cast<uint8_t *>(out);
  for (size_t i = 0; i < size; ++i) {
    if (std::from_chars(text.data() + i * 2, text.data() + i * 2 + 2, bytes[i],
                        16)
            .ec != std::errc{})
      return false;
  }
  return true;
}

std::string peer_key(const game::net::XNADDR &address) {
  return std::string(reinterpret_cast<const char *>(address.addrBuff),
                     sizeof(game::net::XNADDR));
}

// Makes room for one more peer that asked to join. Those that never became a
// member go first, oldest first, and no address gets more than a few
void make_room_for_asking_peer(const game::net::netadr_t &endpoint) {
  const auto drop_oldest = [](const auto &wanted) {
    lobbyPeerMap_t::iterator oldest = lobby_peers.end();
    for (lobbyPeerMap_t::iterator i = lobby_peers.begin();
         i != lobby_peers.end(); ++i) {
      if (i->second.asked && wanted(i->second) &&
          (oldest == lobby_peers.end() ||
           i->second.order < oldest->second.order))
        oldest = i;
    }
    if (oldest == lobby_peers.end())
      return false;
    lobby_peers.erase(oldest);
    return true;
  };
  const auto count = [](const auto &wanted) {
    return std::ranges::count_if(
        lobby_peers, [&](const lobbyPeerMap_t::value_type &peer) {
          return peer.second.asked && wanted(peer.second);
        });
  };

  const auto same_ip = [&endpoint](const lobby_peer &peer) {
    return peer.endpoint.addr == endpoint.addr;
  };
  while (std::cmp_greater_equal(count(same_ip), MAX_ASKING_PEERS_PER_IP) &&
         drop_oldest(same_ip)) {
  }

  const auto any = [](const lobby_peer &) { return true; };
  const auto unused = [](const lobby_peer &peer) { return !peer.used; };
  while (std::cmp_greater_equal(count(any), MAX_ASKING_PEERS) &&
         (drop_oldest(unused) || drop_oldest(any))) {
  }
}

// Says whether the peer is known at this address now
bool add_peer(const game::net::XNADDR &address,
              const game::net::netadr_t &endpoint, const bool asked = false) {
  {
    std::scoped_lock lock(peers_mutex);
    const std::string key = peer_key(address);
    const lobbyPeerMap_t::iterator known = lobby_peers.find(key);
    if (asked && known != lobby_peers.end()) {
      // Asking doesn't take the place of the host we joined ourselves, or of
      // a member who is somewhere else
      if (!known->second.asked ||
          (known->second.used && known->second.endpoint.addr != endpoint.addr))
        return false;
    } else if (asked) {
      make_room_for_asking_peer(endpoint);
    }
    lobby_peer &peer = lobby_peers[key];
    peer.endpoint = endpoint;
    peer.asked = asked;
    peer.order = ++next_peer_order;
  }
  // Everyone's profiles are far larger than the packet that asks for them
  static utils::rate_limiter limiter{0.2, 2.0};
  if (!asked || limiter.allow(endpoint.addr))
    profile_infos::distribute_profile_infos_to_user(endpoint);
  return true;
}

std::optional<game::net::netadr_t> find_peer(const game::net::XNADDR &address) {
  constexpr size_t ENDPOINT_SIZE = 6;
  std::scoped_lock lock(peers_mutex);
  if (const lobbyPeerMap_t::iterator peer = lobby_peers.find(peer_key(address));
      peer != lobby_peers.end()) {
    peer->second.used = true;
    return peer->second.endpoint;
  }

  std::optional<game::net::netadr_t> match;
  for (const auto &[key, peer] : lobby_peers) {
    if (std::memcmp(key.data(), address, ENDPOINT_SIZE) == 0) {
      if (match)
        return std::nullopt;
      match = peer.endpoint;
    }
  }
  return match;
}

bool dw_common_addr_to_netadr_stub(game::net::netadr_t *netadr,
                                   const game::net::XNADDR &common_addr,
                                   const game::net::bdSecurityID *sec_id) {
  if (const std::optional<game::net::netadr_t> peer = find_peer(common_addr)) {
    *netadr = *peer;
    return true;
  }
  return dw_common_addr_to_netadr_hook.invoke<bool>(netadr, common_addr,
                                                    sec_id);
}

int32_t dw_get_connection_status_stub(const game::net::netadr_t *netadr) {
  constexpr int32_t CONNECTED = 2;
  return is_lobby_peer(*netadr)
             ? CONNECTED
             : dw_get_connection_status_hook.invoke<int32_t>(netadr);
}

game::net::HostInfo *lobby_host_info(
    const game::lobby::LobbyType type = game::lobby::LobbyType::PRIVATE) {
  if (!game::lobby::LobbyHost_IsHost(type))
    return nullptr;
  game::lobby::session::LobbySession *session =
      game::lobby::LobbyHostData_GetSession(type);
  return session ? &session->host.info : nullptr;
}

bool is_lobby_address(const game::net::netadr_t &address) {
  return network::is_connectable_address(address) ||
         (network::is_ip_address(address) && address.ipv4.a == 127);
}

bool hosting_match() {
  return getinfo::is_host() && !game::com::Com_IsRunningUILevel();
}

std::optional<game::net::netadr_t> dedicated_server() {
  if (hosting_match() || !game::com::Com_IsInGame() ||
      !party::cl_connected_to_dedi.get_bool())
    return std::nullopt;
  const game::net::netadr_t server = party::get_connected_server();
  if (server != party::get_connect_host() ||
      !network::is_connectable_address(server))
    return std::nullopt;
  return server;
}

// What a friend needs to follow us into the match we joined
std::optional<std::string> joined_match_route() {
  if (!joined || hosting_match() || !game::com::Com_IsInGame() ||
      !network::are_addresses_equal(party::get_connected_server(),
                                    joined->host))
    return std::nullopt;
  return joined->token.starts_with(PRIVATE_TOKEN_PREFIX)
             ? std::format("{}{}", HOST_ID_PREFIX, joined->friend_id)
             : joined->token;
}

bool can_host() {
  return hosting_match() || lobby_host_info() ||
         lobby_host_info(game::lobby::LobbyType::GAME) || dedicated_server();
}

void show_error(const std::string &message) {
  game::ui::UI_OpenErrorPopupWithMessage(game::LOCAL_CLIENT_0,
                                         game::errorCode::UI, message.c_str());
}

void connect_to(const game::net::netadr_t &endpoint) {
  const std::string address = network::address_to_string(endpoint);
  if (!address.empty()) {
    party::connect(endpoint);
  }
}

void request_lobby(const game::net::netadr_t &host, const std::string &token,
                   std::function<void()> fallback = {}) {
  const game::net::HostInfo *own = lobby_host_info();
  if (!own) {
    if (fallback) {
      fallback();
      return;
    }
    show_error("Open the Multiplayer or Zombies menu first, then join your "
               "friend again.");
    return;
  }
  lobby_joining = {true, token, host, std::chrono::steady_clock::now() + 4s,
                   std::move(fallback)};
  network::send(host, "lobbyJoin",
                token + " " +
                    to_hex(own->serializedAdr.addrBuff,
                           sizeof(own->serializedAdr.addrBuff)));
}

void complete_join(const game::net::netadr_t &endpoint) {
  if (joining.active) {
    joining.active = false;
    joined = joined_match{joining.token, joining.friend_id, endpoint};
    request_lobby(endpoint, joining.token);
  }
}

void show_join_failure(const uint16_t port) {
  show_error(std::format(
      "Could not reach your friend.\n\nAsk your friend to restart their game, "
      "then try again. If it keeps failing, the host can enable UPnP on their "
      "router or forward UDP port {} to their PC, and both of you should allow "
      "Oh-Boiii through Windows Firewall. Swapping who hosts also works.",
      port ? port : local_port()));
}

void lobby_join_complete(int32_t, const game::lobby::join::JoinResult result) {
  using game::lobby::join::JoinResult;
  const std::function<void()> fallback = std::exchange(game_join_fallback, {});
  if (result != JoinResult::SUCCESS && fallback) {
    fallback();
    return;
  }
  std::string message;
  switch (result) {
  case JoinResult::SUCCESS:
    return;
  case JoinResult::LOBBY_FULL:
  case JoinResult::COULD_NOT_RESERVE:
    message = "Your friend's lobby is full.";
    break;
  case JoinResult::NOT_JOINABLE_NOT_IDLE:
  case JoinResult::MIGRATE_IN_PROGRESS:
    message = "Your friend's lobby is busy starting or changing a match. Try "
              "again in a few seconds.";
    break;
  case JoinResult::JOIN_DISABLED:
  case JoinResult::NOT_JOINABLE_NOT_HOSTING:
  case JoinResult::NOT_JOINABLE_CLOSED:
  case JoinResult::NOT_JOINABLE_INVITE_ONLY:
  case JoinResult::NOT_JOINABLE_FRIENDS_ONLY:
    message = "Your friend's party is closed. Ask them to open it to friends.";
    break;
  case JoinResult::NETWORK_MODE_MISMATCH:
    message = "One of you is in LAN or offline mode. Both of you need to be "
              "in online play.";
    break;
  case JoinResult::MISMATCH_PROTOCOL_VERSION:
  case JoinResult::MISMATCH_NETFIELD_CHECKSUM:
  case JoinResult::MISMATCH_FFOTD_VERSION_TO_NEW:
  case JoinResult::MISMATCH_FFOTD_VERSION_TO_OLD:
  case JoinResult::MISMATCH_PLAYLISTID:
  case JoinResult::MISMATCH_PLAYLIST_VERSION_TO_NEW:
  case JoinResult::MISMATCH_PLAYLIST_VERSION_TO_OLD:
    message = "Your game doesn't match your friend's. Both of you should "
              "update Oh-Boiii to the same version.";
    break;
  case JoinResult::JOIN_ALREADY_IN_PROGRESS:
    message = "Already joining a lobby. Please wait.";
    break;
  case JoinResult::INVALID:
    message = "Your friend's lobby refused the join. Try again in a few "
              "seconds.";
    break;
  default:
    message = std::format(
        "Your friend's lobby stopped responding while joining (code {}). Try "
        "again. If it keeps failing, a firewall is blocking UDP traffic: "
        "allow Oh-Boiii through Windows Firewall on both PCs.",
        static_cast<uint32_t>(result));
    break;
  }
  show_error(message);
}

void join_lobby(const game::net::netadr_t &host,
                const std::vector<std::string> &parts) {
  game::net::HostInfo info{};
  info.xuid = std::strtoull(parts[1].c_str(), nullptr, 16);
  info.serializedAdr.valid = 1;
  if (!info.xuid ||
      !from_hex(parts[2], info.serializedAdr.addrBuff,
                sizeof(info.serializedAdr.addrBuff)) ||
      !from_hex(parts[3], &info.secId, sizeof(info.secId)) ||
      !from_hex(parts[4], &info.secKey, sizeof(info.secKey)))
    return;

  const game::lobby::LobbyType target = parts[5] == "game"
                                            ? game::lobby::LobbyType::GAME
                                            : game::lobby::LobbyType::PRIVATE;
  std::vector<std::string> content{"", "", ""};
  size_t name_index = 6;
  if (parts[6].starts_with("c:")) {
    content = utils::string::split(parts[6].substr(2), ':');
    content.resize(3);
    name_index = 7;
  }
  std::string name;
  for (size_t i = name_index; i < parts.size(); ++i)
    name.append(name.empty() ? "" : " ").append(parts[i]);
  utils::string::copy(info.name, name.c_str());

  if (target == game::lobby::LobbyType::GAME) {
    game_lobby_host = {host, info.xuid};
    if (!game_join_fallback) {
      game_join_fallback = [host] { connect_to(host); };
    }
  } else {
    game_join_fallback = {};
  }

  const auto fail = [](const std::string &message) {
    if (const std::function<void()> fallback =
            std::exchange(game_join_fallback, {})) {
      fallback();
    } else if (!message.empty()) {
      show_error(message);
    }
  };

  const bool on_server =
      server_lobby && network::are_addresses_equal(*server_lobby, host);
  if ((game::com::Com_IsInGame() && !on_server) || !lobby_host_info()) {
    fail("Leave your current match to join your friend's lobby.");
    return;
  }

  const std::string &mod = content[0];
  const std::string &map = content[1];
  const std::string &usermap = content[2];
  const std::string host_mod =
      mod.empty() && !usermap.empty() ? std::string{"usermaps"} : mod;
  const std::string loaded_mod = game::ugc::UGC_ActiveMod_PublisherId();
  const bool same_mod =
      loaded_mod == host_mod || (host_mod.empty() && loaded_mod == "usermaps");
  const bool needs_usermaps = host_mod == "usermaps" && loaded_mod.empty();
  if (needs_usermaps) {
    game_join_fallback = {};
  } else if (game_join_fallback && !same_mod) {
    fail({});
    return;
  }

  std::vector<fastdl::server_item> needed;
  if (!mod.empty() && mod != "usermaps") {
    needed.push_back({game::ZoneType::MOD, mod, mod});
  }
  if (target == game::lobby::LobbyType::GAME && !map.empty()) {
    if (!workshop::check_stock_map(map)) {
      game_join_fallback = {};
      return;
    }
    if (!workshop::is_stock_map(map)) {
      needed.push_back({game::ZoneType::USERMAP, map, usermap});
    }
  }
  if (!std::ranges::all_of(needed, workshop::is_installed)) {
    const std::function<void()> connect = std::exchange(game_join_fallback, {});
    workshop::get_missing_content(
        info.name, std::move(needed),
        [connect,
         friend_id = joining.friend_id](const workshop::join_content result) {
          if (result == workshop::join_content::stopped) {
            return;
          }
          if (friend_id) {
            friends::connect_to_friend(friend_id);
          } else if (connect) {
            connect();
          }
        });
    return;
  }

  if (!same_mod) {
    workshop::setup_same_mod_as_host(game::LOCAL_CLIENT_0, usermap, host_mod);
    scheduler::once(
        [friend_id = joining.friend_id] {
          friends::connect_to_friend(friend_id);
        },
        scheduler::pipeline::main, 3s);
    return;
  }

  add_peer(info.serializedAdr.addrBuff, host);
  // A dedicated server has no party to take anywhere
  if (!on_server)
    lobby_leader = host;
  using game::lobby::LobbyType;
  if (!game::lobby::join::LobbyJoin_Begin(
          0,
          game::com::Com_LocalClient_GetControllerIndex(game::LOCAL_CLIENT_0),
          LobbyType::PRIVATE, target, lobby_join_complete)) {
    fail("Already joining a lobby. Please wait.");
    return;
  }
  game::lobby::join::LobbyJoin_Add(
      info.xuid, info.name, &info.secId, &info.secKey, &info.serializedAdr,
      target == LobbyType::GAME ? game::lobby::join::JoinType::PLAYLIST
                                : game::lobby::join::JoinType::FRIEND,
      0);
  game::lobby::join::LobbyJoin_Finalize();
}

void update_punching() {
  const std::chrono::steady_clock::time_point now =
      std::chrono::steady_clock::now();

  if (joining.active) {
    if (now >= joining.expires && !joining.retried) {
      printf("[Friends] Could not reach your friend yet, retrying\n");
      joining.retried = true;
      joining.candidates.clear();
      joining.rejected_by.clear();
      joining.expires = now + JOIN_TIMEOUT;
      joining.next_rendezvous = now;
    } else if (now >= joining.expires) {
      const game::net::netadr_t fallback =
          network::address_from_string(joining.fallback);
      joining.active = false;
      if (joining.candidates.empty())
        printf("[Friends] The master server did not send your friend's "
               "address\n");
      else
        printf("[Friends] Could not reach your friend directly (%zu "
               "addresses tried)\n",
               joining.candidates.size());
      if (network::is_connectable_address(fallback))
        request_lobby(fallback, joining.token);
      else
        show_join_failure(fallback.port);
    } else {
      if (joining.candidates.empty() && now >= joining.next_rendezvous) {
        send_rendezvous(masters_for(joining.token), "privJoin", joining.token);
        joining.next_rendezvous = now + 1s;
      }
      for (const game::net::netadr_t &candidate : joining.candidates)
        network::send(candidate, "punch", joining.token);
    }
  }

  if (lobby_joining.active && now >= lobby_joining.expires) {
    lobby_joining.active = false;
    if (const std::function<void()> fallback =
            std::exchange(lobby_joining.fallback, {})) {
      fallback();
    } else {
      printf("[Friends] Your friend's game did not answer\n");
      show_join_failure(lobby_joining.host.port);
    }
  }

  std::erase_if(host_probes, [now](const host_probe &probe) {
    return now >= probe.expires;
  });
  for (const host_probe &probe : host_probes)
    network::send(probe.candidate, "punch", probe.token);
}

void refresh_lobby_buttons() {
  if (const uint16_t global = game::ui::UI_Model_GetGlobalModel()) {
    if (const uint16_t model = game::ui::UI_Model_CreateModelFromPath(
            global, "lobbyRoot.lobbyButtonUpdate"))
      game::ui::UI_Model_ForceNotify(model);
  }
}

void forget_party_token() {
  hosting_token.clear();
  party_nonce.clear();
  checked_proofs.clear();
}

void set_open(const bool enabled) {
  open_to_friends = enabled;
  game::Dvar_SetFromStringByName("nat_open", enabled ? "1" : "0", true);
  game::Dvar_SetFromStringByName("friends_open", enabled ? "1" : "0", true);
  refresh_lobby_buttons();
  game::Dvar_SetFromStringByName("com_pauseSupported", enabled ? "0" : "1",
                                 true);
  if (enabled)
    upnp::open_port(local_port());
  else
    upnp::close_port();
  if (!enabled) {
    registration_confirmed = false;
    identity_warning_shown = false;
    forget_party_token();
    reflected_endpoint.clear();
    host_probes.clear();
  }
}

void update_hosting() {
  if (!open_to_friends) {
    send_friend_publish();
    return;
  }
  if (!can_host())
    return;

  if (hosting_token.empty()) {
    hosting_token = std::string(PRIVATE_TOKEN_PREFIX) + new_token();
    party_nonce = new_token();
    registration_confirmed = false;
    identity_warning_shown = false;
  }
  send_rendezvous(server_list::get_private_masters(), "privRegister",
                  hosting_token);
  send_friend_publish();
}

void receive_lobby_join(const game::net::netadr_t &sender,
                        const network::data_view &data,
                        game::LocalClientNum_t) {
  // The sender's address is easily faked, and each answer is larger than the
  // packet that asks for it
  static utils::rate_limiter limiter{1.0, 5.0};
  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.size() != 2 ||
      (parts[0] == "match"
           ? joinable_lobby().empty()
           : hosting_token.empty() || parts[0] != hosting_token) ||
      !is_lobby_address(sender) || !limiter.allow(sender.addr))
    return;

  // A party is open to friends, who get its token once they've shown who they
  // are. Without it only players on our own network get in, as anyone on the
  // internet can find out an address
  if (parts[0] == "match" && joinable_lobby() == "party" &&
      !own_address::is_on_local_network(sender))
    return;

  if (hosting_match() && !lobby_host_info(game::lobby::LobbyType::GAME)) {
    network::send(sender, "lobbyGame", hosting_token);
    return;
  }

  if (const std::optional<game::net::netadr_t> server = dedicated_server()) {
    network::send(sender, "lobbyGame",
                  parts[0] + " " + network::address_to_string(*server));
    return;
  }

  if (const std::optional<std::string> route = joined_match_route()) {
    network::send(sender, "lobbyGame", parts[0] + " " + *route);
    return;
  }

  const game::net::HostInfo *game_lobby =
      lobby_host_info(game::lobby::LobbyType::GAME);
  const game::net::HostInfo *host = game_lobby ? game_lobby : lobby_host_info();
  game::net::XNADDR peer{};
  if (!host || !from_hex(parts[1], peer.addrBuff, sizeof(peer.addrBuff)))
    return;

  if (!add_peer(peer, sender, true))
    return;
  const std::string mod = workshop::get_mod_publisher_id();
  const game::ugc::UGCItem &active_usermap = *game::ugc::active_usermap;
  const bool on_usermap = mod == "usermaps" && active_usermap.publisherId[0];
  std::string map =
      on_usermap
          ? std::string(active_usermap.internalName)
          : std::string(game::get_dvar_string("ui_mapname").value_or(""));

  const bool numeric_map = utils::string::is_numeric(map.data());
  const game::ugc::OptionalUGCItemRef usermap_item =
      numeric_map ? game::ugc::UGC_GetUsermapByPublisherId(map.c_str())
                  : game::ugc::UGC_GetUsermapByInternalName(map);
  const std::string usermap_id =
      usermap_item.has_value() ? std::string(usermap_item->get().publisherId)
      : on_usermap             ? std::string(active_usermap.publisherId)
      : numeric_map            ? map
                               : std::string{};
  if (usermap_item.has_value() && usermap_item->get().internalName[0]) {
    map = usermap_item->get().internalName;
  }
  network::send(sender, "lobbyHost",
                std::format("{} {:x} {} {} {} {} c:{}:{}:{} {}", parts[0],
                            host->xuid,
                            to_hex(host->serializedAdr.addrBuff,
                                   sizeof(host->serializedAdr.addrBuff)),
                            to_hex(&host->secId, sizeof(host->secId)),
                            to_hex(&host->secKey, sizeof(host->secKey)),
                            game_lobby ? "game" : "party",
                            mod == "usermaps" ? std::string{} : mod, map,
                            usermap_id, host->name));
}

bool from_lobby_request(const game::net::netadr_t &sender,
                        const std::string &token) {
  // Only the host we asked may answer. A server's token is the same for
  // everyone, so anyone else could send us wherever they liked
  if (!lobby_joining.active || token != lobby_joining.token ||
      !is_lobby_address(sender) ||
      !network::are_addresses_equal(sender, lobby_joining.host))
    return false;
  lobby_joining.active = false;
  game_join_fallback = std::exchange(lobby_joining.fallback, {});
  return true;
}

void receive_lobby_host(const game::net::netadr_t &sender,
                        const network::data_view &data,
                        game::LocalClientNum_t) {
  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.size() >= 7 && from_lobby_request(sender, parts[0]))
    scheduler::once([sender, parts] { join_lobby(sender, parts); },
                    scheduler::pipeline::main);
}

void receive_lobby_follow(const game::net::netadr_t &sender,
                          const network::data_view &data,
                          game::LocalClientNum_t) {
  // Hosting an empty party of our own doesn't make us a leader, so only one
  // with members stays behind
  if (has_party_members() || game::com::Com_IsInGame() ||
      !is_lobby_leader(sender))
    return;
  const game::net::netadr_t server =
      network::address_from_string(payload_string(data));
  if (!network::is_connectable_address(server))
    return;
  lobby_leader.reset();
  {
    std::scoped_lock lock(peers_mutex);
    std::erase_if(lobby_peers, [&](const lobbyPeerMap_t::value_type &peer) {
      return network::are_addresses_equal(peer.second.endpoint, sender);
    });
  }
  scheduler::once([server] { party::connect(server); },
                  scheduler::pipeline::main);
}

void join_host(const game::XUID host_id) {
  refresh_friends({host_id}, [](const std::vector<friend_presence> &found) {
    if (found.empty() || found.front().token.empty()) {
      show_error("Your friend is in someone else's match. You can join it once "
                 "that host has added you as a friend and opened their party.");
      return;
    }
    const friend_presence &host = found.front();
    friends::join_if_trusted(host.steam_id, host.endpoint, host.proven, [host] {
      begin_join(host.token, host.endpoint, host.steam_id);
    });
  });
}

void receive_lobby_game(const game::net::netadr_t &sender,
                        const network::data_view &data,
                        game::LocalClientNum_t) {
  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.empty() || !from_lobby_request(sender, parts[0]))
    return;

  const std::function<void()> fallback = std::exchange(game_join_fallback, {});
  if (parts.size() > 1) {
    const game::net::netadr_t server = network::address_from_string(parts[1]);
    if (network::is_connectable_address(server)) {
      scheduler::once([server] { connect_to(server); },
                      scheduler::pipeline::main);
      return;
    }
    if (parts[1].starts_with(HOST_ID_PREFIX)) {
      const game::XUID host_id =
          std::strtoull(parts[1].c_str() + HOST_ID_PREFIX.size(), nullptr, 10);
      scheduler::once([host_id] { join_host(host_id); },
                      scheduler::pipeline::main);
      return;
    }
    if (valid_token(parts[1])) {
      scheduler::once([token = parts[1]] { begin_join(token, {}, 0); },
                      scheduler::pipeline::main);
      return;
    }
  }
  scheduler::once(
      fallback ? fallback : [sender] { connect_to(sender); },
      scheduler::pipeline::main);
}

void receive_register_ack(const game::net::netadr_t &sender,
                          const network::data_view &data,
                          game::LocalClientNum_t) {
  if (!is_rendezvous(sender) || hosting_token.empty())
    return;

  const game::net::netadr_t endpoint =
      network::address_from_string(payload_string(data));
  if (network::is_connectable_address(endpoint)) {
    reflected_endpoint = network::address_to_string(endpoint);
    registration_confirmed = true;
  }
}

void receive_peer(const game::net::netadr_t &sender,
                  const network::data_view &data, game::LocalClientNum_t) {
  if (!is_rendezvous(sender))
    return;

  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.size() < 2 || !valid_token(parts.front()))
    return;

  const std::basic_string<char> &token = parts.front();
  if (joining.active && token == joining.token) {
    for (size_t i = 1; i < parts.size(); ++i)
      add_join_candidate(parts[i]);
    return;
  }

  if (token != hosting_token)
    return;

  for (size_t i = 1; i < parts.size() && host_probes.size() < MAX_CANDIDATES;
       ++i) {
    const game::net::netadr_t candidate =
        network::address_from_string(parts[i]);
    if (!network::is_connectable_address(candidate))
      continue;
    const bool duplicate = std::any_of(host_probes.begin(), host_probes.end(),
                                       [&candidate](const host_probe &probe) {
                                         return network::are_addresses_equal(
                                             probe.candidate, candidate);
                                       });
    if (!duplicate)
      host_probes.push_back(
          {token, candidate, std::chrono::steady_clock::now() + 10s});
  }
}

void receive_rejection(const game::net::netadr_t &sender,
                       const network::data_view &, game::LocalClientNum_t) {
  if (!is_rendezvous(sender) || !joining.active ||
      !joining.candidates.empty() ||
      !server_list::all_answered(masters_for(joining.token),
                                 joining.rejected_by, sender))
    return;
  printf("[Friends] Your friend's party is no longer open on any master "
         "server\n");
  joining.expires = std::chrono::steady_clock::now();
}

void receive_punch(const game::net::netadr_t &sender,
                   const network::data_view &data, game::LocalClientNum_t) {
  const std::string token = payload_string(data);
  const bool valid_join = joining.active && token == joining.token;
  const bool valid_host = !hosting_token.empty() && token == hosting_token;
  if ((!valid_join && !valid_host) || !network::is_connectable_address(sender))
    return;

  network::send(sender, "punchAck", token);
  if (valid_join)
    complete_join(sender);
}

void receive_punch_ack(const game::net::netadr_t &sender,
                       const network::data_view &data, game::LocalClientNum_t) {
  const std::string token = payload_string(data);
  if (joining.active && token == joining.token &&
      network::is_connectable_address(sender))
    complete_join(sender);
}

bool is_private_master(const game::net::netadr_t &sender) {
  return std::ranges::any_of(server_list::get_private_masters(),
                             [&sender](const game::net::netadr_t &master) {
                               return sender.addr == master.addr &&
                                      sender.port == master.port;
                             });
}

friend_lookup::lookup::server_id server_id(const game::net::netadr_t &master) {
  return static_cast<uint64_t>(master.addr) << 16 | master.port;
}

// Nothing if the reply isn't one we understand. The shared lists don't check
// IDs, so they can't say that one is proven
std::optional<bool> read_proven(const game::net::netadr_t &sender,
                                const std::string &version) {
  if (version == "1")
    return false;
  if (version == PROVEN_VERSION && is_private_master(sender))
    return true;
  return std::nullopt;
}

template <typename F>
void update_lookup(const std::string &request, const F &update) {
  bool complete{};
  {
    std::scoped_lock lock(lookup_mutex);
    const lookupMap_t::iterator found = lookup_requests.find(request);
    if (found == lookup_requests.end())
      return;
    update(found->second.lookup);
    complete = found->second.lookup.is_complete();
  }
  if (complete) {
    scheduler::once([request] { finish_lookup(request); },
                    scheduler::pipeline::main);
  }
}

void receive_friend_presence(const game::net::netadr_t &sender,
                             const network::data_view &data,
                             game::LocalClientNum_t) {
  if (!is_rendezvous(sender))
    return;
  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.size() != 5 || !valid_token(parts[3]))
    return;
  const std::optional<bool> proven = read_proven(sender, parts[0]);
  if (!proven)
    return;
  const game::net::netadr_t endpoint = network::address_from_string(parts[4]);
  friend_presence found{std::strtoull(parts[2].c_str(), nullptr, 10), parts[3],
                        network::is_connectable_address(endpoint)
                            ? network::address_to_string(endpoint)
                            : std::string{},
                        *proven};
  update_lookup(parts[1], [&](friend_lookup::lookup &lookup) {
    lookup.add_presence(server_id(sender), std::move(found));
  });
}

void receive_friend_status(const game::net::netadr_t &sender,
                           const network::data_view &data, const bool online) {
  if (!is_rendezvous(sender))
    return;
  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.size() != 3)
    return;
  const std::optional<bool> proven = read_proven(sender, parts[0]);
  if (!proven)
    return;
  update_lookup(parts[1], [&](friend_lookup::lookup &lookup) {
    lookup.add_status(server_id(sender),
                      std::strtoull(parts[2].c_str(), nullptr, 10), online,
                      *proven);
  });
}

void receive_friend_offline(const game::net::netadr_t &sender,
                            const network::data_view &data,
                            game::LocalClientNum_t) {
  receive_friend_status(sender, data, false);
}

void receive_friend_online(const game::net::netadr_t &sender,
                           const network::data_view &data,
                           game::LocalClientNum_t) {
  receive_friend_status(sender, data, true);
}

// Friends lists refresh often, so a proof is kept for as long as it's good
const party_proof::proof &get_own_proof(const game::XUID host_id,
                                        const std::string &nonce) {
  static std::unordered_map<game::XUID,
                            std::pair<std::string, party_proof::proof>>
      proofs;
  auto &[proven_nonce, proof] = proofs[host_id];
  if (proven_nonce != nonce) {
    proof = party_proof::create(auth::get_client_key(), host_id, nonce);
    proven_nonce = nonce;
  }
  return proof;
}

// A friend's party is open, so ask them to let us in
void receive_friend_open(const game::net::netadr_t &sender,
                         const network::data_view &data,
                         game::LocalClientNum_t) {
  if (!is_private_master(sender))
    return;
  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.size() != 4 || !valid_token(parts[3]))
    return;
  const std::optional<bool> proven = read_proven(sender, parts[0]);
  if (!proven)
    return;
  const game::XUID steam_id = std::strtoull(parts[2].c_str(), nullptr, 10);
  bool wanted{};
  update_lookup(parts[1], [&](friend_lookup::lookup &lookup) {
    wanted = lookup.is_waiting_for(steam_id);
    lookup.set_open(steam_id, *proven);
  });
  if (!wanted)
    return;
  // Asking with the same version has the list check that it's still the player
  // who proved the ID
  scheduler::once(
      [sender, version = parts[0], request = parts[1], steam_id,
       nonce = parts[3]] {
        const party_proof::proof &proof = get_own_proof(steam_id, nonce);
        network::send(sender, "friendAsk",
                      std::format("{} {} {} {} {} {}", version, request,
                                  steam_id, auth::get_client_key().get_hash(),
                                  proof.public_key, proof.signature));
      },
      scheduler::pipeline::main);
}

// A private list wants to know that our ID is ours before friends hear of it
void receive_friend_prove(const game::net::netadr_t &sender,
                          const network::data_view &data,
                          game::LocalClientNum_t) {
  if (!is_private_master(sender))
    return;
  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.size() != 3 || parts[0] != "1" || !valid_token(parts[2]))
    return;
  scheduler::once(
      [sender, parts] {
        const utils::cryptography::ecc::key &key = auth::get_client_key();
        const std::string id = std::to_string(key.get_hash());
        if (parts[1] != id)
          return;
        // It asks with each message until our answer arrives
        static std::string signed_challenge;
        static party_proof::proof proof;
        if (signed_challenge != parts[2]) {
          proof = party_proof::create_for_list(key, parts[2]);
          signed_challenge = parts[2];
        }
        network::send(sender, "friendProof",
                      std::format("1 {} {} {} {}", id, parts[2],
                                  proof.public_key, proof.signature));
      },
      scheduler::pipeline::main);
}

bool may_join(const game::XUID player_id, const party_proof::proof &proof) {
  if (!friends::is_friend(player_id))
    return false;
  if (const auto checked = checked_proofs.find(player_id);
      checked != checked_proofs.end() &&
      checked->second.public_key == proof.public_key &&
      checked->second.signature == proof.signature)
    return true;
  if (!party_proof::verify(proof, player_id, auth::get_guid(), party_nonce))
    return false;
  checked_proofs.insert_or_assign(player_id, proof);
  return true;
}

void answer_party_ask(const game::net::netadr_t &master,
                      const std::vector<std::string> &parts) {
  if (hosting_token.empty())
    return;
  const game::XUID player_id = std::strtoull(parts[2].c_str(), nullptr, 10);
  const bool allowed = may_join(player_id, {parts[3], parts[4]});
  network::send(master, "partyAnswer",
                std::format("1 {} {}", parts[1],
                            allowed ? hosting_token : std::string("-")));
}

void receive_party_ask(const game::net::netadr_t &sender,
                       const network::data_view &data, game::LocalClientNum_t) {
  if (!is_private_master(sender))
    return;
  const std::vector<std::string> parts = fields(payload_string(data));
  if (parts.size() != 5 || parts[0] != "1" || !valid_token(parts[1]))
    return;
  scheduler::once([sender, parts] { answer_party_ask(sender, parts); },
                  scheduler::pipeline::main);
}
} // namespace

std::string get_host_token() {
  return registration_confirmed ? hosting_token : std::string{};
}

std::string get_host_endpoint() {
  if (const std::string mapped = upnp::external_endpoint(); !mapped.empty())
    return mapped;
  if (hosting_token.empty() || !registration_confirmed)
    return {};
  if (!reflected_endpoint.empty())
    return reflected_endpoint;
  return local_endpoint();
}

void begin_join(const std::string &token, const std::string &fallback_address,
                const uint64_t friend_id) {
  if (!valid_token(token)) {
    show_error(
        "Your friend's party is closed. Ask them to open it to friends.");
    return;
  }

  if (joining.active && joining.token == token)
    return;

  joining = {};
  joining.active = true;
  joining.friend_id = friend_id;
  joining.token = token;
  const game::net::netadr_t fallback =
      network::address_from_string(fallback_address);
  if (network::is_connectable_address(fallback))
    joining.fallback = network::address_to_string(fallback);
  joining.expires = std::chrono::steady_clock::now() + JOIN_TIMEOUT;
  joining.next_rendezvous = std::chrono::steady_clock::now() + 1s;
  send_rendezvous(masters_for(token), "privJoin", token);
  toast::show("Friends", "Joining your friend...", "t7_icon_connect_overlays");
}

std::string joinable_lobby() {
  if (hosting_match() || game::is_server()) {
    return lobby_host_info(game::lobby::LobbyType::GAME) ? "game" : "";
  }
  return open_to_friends && lobby_host_info() ? "party" : "";
}

void join_match_lobby(const game::net::netadr_t &host,
                      std::function<void()> fallback) {
  const auto deadline = std::chrono::steady_clock::now() + 20s;
  scheduler::schedule(
      [=] {
        if (!lobby_host_info() && std::chrono::steady_clock::now() < deadline) {
          return scheduler::COND_CONTINUE;
        }
        request_lobby(host, "match", fallback);
        return scheduler::COND_END;
      },
      scheduler::pipeline::main, 250ms);
}

bool has_party_lobby() {
  return lobby_host_info() && game::lobby::LobbyHost_GetClientCount(
                                  game::lobby::LobbyType::PRIVATE,
                                  game::lobby::LobbyClientType::LOCAL) > 0;
}

bool has_party_members() {
  return lobby_host_info() && game::lobby::LobbyHost_GetClientCount(
                                  game::lobby::LobbyType::PRIVATE,
                                  game::lobby::LobbyClientType::REMOTE) > 0;
}

bool has_followers() {
  // In the Zombies menus friends join our game lobby instead of our party
  return has_party_members() ||
         (lobby_host_info(game::lobby::LobbyType::GAME) &&
          game::lobby::LobbyHost_GetClientCount(
              game::lobby::LobbyType::GAME,
              game::lobby::LobbyClientType::REMOTE) > 0);
}

void send_party_to_server(const game::net::netadr_t &server) {
  if (!has_followers())
    return;
  std::vector<game::net::netadr_t> members;
  {
    std::scoped_lock lock(peers_mutex);
    for (const auto &[key, peer] : lobby_peers) {
      if (!network::are_addresses_equal(peer.endpoint, server) &&
          std::ranges::none_of(members, [&](const game::net::netadr_t &m) {
            return network::are_addresses_equal(m, peer.endpoint);
          }))
        members.push_back(peer.endpoint);
    }
  }
  for (const game::net::netadr_t &member : members)
    network::send(member, "lobbyFollow", network::address_to_string(server));
}

// Find Match, our own matches and a party leader's lobby also count as a game
// lobby, so check it's the one this host told us about
bool in_game_lobby_of(const game::net::netadr_t &host) {
  const game::lobby::session::LobbySession *session =
      game::lobby::client::LobbyClient_GetSession(game::lobby::LobbyType::GAME);
  return session &&
         session->active != game::lobby::session::SessionActive::INACTIVE &&
         game_lobby_host &&
         network::are_addresses_equal(game_lobby_host->first, host) &&
         session->host.info.xuid == game_lobby_host->second;
}

bool in_friends_lobby() {
  using game::lobby::LobbyType;
  const auto in_lobby = [](const LobbyType type) {
    const game::lobby::session::LobbySession *session =
        game::lobby::client::LobbyClient_GetSession(type);
    return session &&
           session->active != game::lobby::session::SessionActive::INACTIVE &&
           !game::lobby::LobbyHost_IsHost(type);
  };
  return in_lobby(LobbyType::PRIVATE) ||
         (in_lobby(LobbyType::GAME) && game_lobby_host &&
          !party::is_dedi_server(game_lobby_host->first));
}

void join_server_lobby(const game::net::netadr_t &server) {
  server_lobby = server;
  request_lobby(server, "match", [] {});
}

void leave_server_lobby() {
  if (!server_lobby) {
    return;
  }
  std::scoped_lock lock(peers_mutex);
  std::erase_if(lobby_peers, [](const lobbyPeerMap_t::value_type &peer) {
    return network::are_addresses_equal(peer.second.endpoint, *server_lobby);
  });
  server_lobby.reset();
}

bool is_lobby_peer(const game::net::netadr_t &address) {
  std::scoped_lock lock(peers_mutex);
  return std::ranges::any_of(
      lobby_peers, [&address](lobbyPeerMap_t::value_type &peer) {
        return network::are_addresses_equal(peer.second.endpoint, address);
      });
}

bool is_lobby_leader(const game::net::netadr_t &address) {
  return lobby_leader && network::are_addresses_equal(*lobby_leader, address);
}

std::vector<game::net::netadr_t> get_lobby_peers() {
  std::scoped_lock lock(peers_mutex);
  std::vector<game::net::netadr_t> peers;
  for (const auto &[key, peer] : lobby_peers) {
    peers.push_back(peer.endpoint);
  }
  return peers;
}

bool is_rendezvous(const game::net::netadr_t &sender) {
  const std::vector<game::net::netadr_t> masters =
      server_list::get_master_servers();
  return std::ranges::any_of(
      masters, [&sender](const game::net::netadr_t &master) {
        return sender.addr == master.addr && sender.port == master.port;
      });
}

void send_invite(const uint64_t steam_id, const std::string &sender_name) {
  const game::XUID friend_code = auth::get_guid();
  if (!friend_code || !steam_id)
    return;
  const std::string payload =
      std::format("1 {} {} {}", steam_id, friend_code, sender_name);
  for (const game::net::netadr_t &master : server_list::get_master_servers())
    network::send(master, "friendInvite", payload);
}

bool set_open_to_friends(const bool enabled) {
  if (enabled && !can_host())
    return false;
  set_open(enabled);
  update_hosting();
  return true;
}

void renew_party_token() {
  if (hosting_token.empty())
    return;
  forget_party_token();
  update_hosting();
}

void refresh_friends(const std::vector<game::XUID> &steam_ids,
                     lookup_callback callback) {
  std::unordered_set<game::XUID> pending;
  for (const game::XUID steam_id : steam_ids) {
    if (steam_id)
      pending.insert(steam_id);
  }
  if (pending.empty()) {
    scheduler::once(
        [done = std::move(callback)]() mutable {
          if (done)
            done(std::vector<friend_presence>{});
        },
        scheduler::pipeline::main);
    return;
  }

  const std::vector<game::net::netadr_t> masters =
      server_list::get_master_servers();
  std::unordered_set<friend_lookup::lookup::server_id> servers;
  for (const game::net::netadr_t &master : masters)
    servers.insert(server_id(master));

  std::string request;
  {
    std::scoped_lock lock(lookup_mutex);
    do {
      request = new_token();
    } while (lookup_requests.contains(request));
    lookup_requests.emplace(request, lookup_state{{pending, std::move(servers)},
                                                  std::move(callback)});
  }
  for (const game::XUID steam_id : pending) {
    const std::string payload = std::format("1 {} {}", request, steam_id);
    for (const game::net::netadr_t &master : masters)
      network::send(master, "friendLookup",
                    is_private_master(master)
                        ? std::format("{} {}", payload, KNOWS_PROOF)
                        : payload);
  }

  scheduler::once([request] { finish_lookup(request); },
                  scheduler::pipeline::main, 2s);
}

class component final : public generic_component {
  DEFINE_COMPONENT_NAME("nat");

public:
  void post_unpack() override {
    dw_common_addr_to_netadr_hook.create(game::dw::dwCommonAddrToNetadr.get(),
                                         dw_common_addr_to_netadr_stub);
    dw_get_connection_status_hook.create(game::dw::dwGetConnectionStatus.get(),
                                         dw_get_connection_status_stub);
    network::on("lobbyJoin", receive_lobby_join);

    if (game::is_server()) {
      return;
    }

    scheduler::once(
        [] {
          game::register_dvar_bool("nat_open", false, game::dvarFlags_e::NONE,
                                   "Allow friends to join this match");
        },
        scheduler::pipeline::main);

    network::on("privRegisterAck", receive_register_ack);
    network::on("privPeer", receive_peer);
    network::on("privReject", receive_rejection);
    network::on("punch", receive_punch);
    network::on("punchAck", receive_punch_ack);
    network::on("friendPresence", receive_friend_presence);
    network::on("friendOffline", receive_friend_offline);
    network::on("friendOnline", receive_friend_online);
    network::on("friendOpen", receive_friend_open);
    network::on("friendProve", receive_friend_prove);
    network::on("partyAsk", receive_party_ask);
    network::on("lobbyHost", receive_lobby_host);
    network::on("lobbyGame", receive_lobby_game);
    network::on("lobbyFollow", receive_lobby_follow);

    scheduler::loop(update_punching, scheduler::pipeline::main, 250ms);
    scheduler::loop(update_hosting, scheduler::pipeline::main,
                    REGISTER_INTERVAL);
  }

  void pre_destroy() override {
    std::scoped_lock lock(lookup_mutex);
    lookup_requests.clear();
  }
};
} // namespace nat

REGISTER_COMPONENT(nat::component)
