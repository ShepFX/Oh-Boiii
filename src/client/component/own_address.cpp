#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include "network.hpp"
#include "own_address.hpp"
#include "scheduler.hpp"
#include "server_list.hpp"
#include "upnp.hpp"

#include <game/utils.hpp>

#include <fastdl/address_filter.hpp>
#include <utils/string.hpp>

namespace own_address {
namespace {
constexpr std::chrono::seconds LOCAL_ADDRESS_LIFETIME = 60s;
constexpr std::chrono::seconds LIST_CHALLENGE_LIFETIME = 60s;
constexpr size_t MAX_LEARNED_ADDRESSES = 16;
constexpr size_t MAX_LIST_CHALLENGES = 16;

struct list_challenge {
  game::net::netadr_t list{};
  std::string challenge;
  std::chrono::steady_clock::time_point asked;
};

struct local_network {
  fastdl::ipv4_address address{};
  int prefix_length{};
};

struct state {
  // What the server lists saw us at
  std::vector<fastdl::ipv4_address> learned;
  std::vector<list_challenge> challenges;
  std::vector<local_network> local;
  std::optional<std::chrono::steady_clock::time_point> local_read;
};

std::mutex state_mutex;
state current;

fastdl::ipv4_address to_ipv4(const game::net::netadr_t &address) {
  return fastdl::make_ipv4(address.ipv4.a, address.ipv4.b, address.ipv4.c,
                           address.ipv4.d);
}

bool is_local(const fastdl::ipv4_address address) {
  return std::ranges::any_of(fastdl::LOCAL_BLOCKS,
                             [address](const fastdl::ipv4_block &block) {
                               return block.contains(address);
                             });
}

std::optional<fastdl::ipv4_address> parse_ipv4(std::string text) {
  // A port doesn't matter. A router can give a match another one
  if (const size_t port = text.find(':'); port != std::string::npos) {
    text.resize(port);
  }
  in_addr parsed{};
  if (text.empty() || inet_pton(AF_INET, text.c_str(), &parsed) != 1) {
    return std::nullopt;
  }
  return ntohl(parsed.s_addr);
}

// The addresses of this PC's network adapters, and how much of each the
// others on its network share. A server that is on the internet without a
// router in between has its address here
std::vector<local_network> read_local_networks() {
  std::vector<local_network> result;
  ULONG size = 16 * 1024;
  std::vector<uint8_t> buffer(size);
  constexpr ULONG flags = GAA_FLAG_SKIP_ANYCAST | GAA_FLAG_SKIP_MULTICAST |
                          GAA_FLAG_SKIP_DNS_SERVER;
  ULONG status = GetAdaptersAddresses(
      AF_INET, flags, nullptr,
      reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &size);
  if (status == ERROR_BUFFER_OVERFLOW) {
    buffer.resize(size);
    status = GetAdaptersAddresses(
        AF_INET, flags, nullptr,
        reinterpret_cast<IP_ADAPTER_ADDRESSES *>(buffer.data()), &size);
  }
  if (status != NO_ERROR) {
    return result;
  }

  for (const IP_ADAPTER_ADDRESSES *adapter =
           reinterpret_cast<const IP_ADAPTER_ADDRESSES *>(buffer.data());
       adapter; adapter = adapter->Next) {
    if (adapter->OperStatus != IfOperStatusUp) {
      continue;
    }
    for (const IP_ADAPTER_UNICAST_ADDRESS *entry = adapter->FirstUnicastAddress;
         entry; entry = entry->Next) {
      const sockaddr *address = entry->Address.lpSockaddr;
      if (!address || address->sa_family != AF_INET ||
          entry->Address.iSockaddrLength <
              static_cast<int>(sizeof(sockaddr_in))) {
        continue;
      }
      result.push_back(
          {ntohl(
               reinterpret_cast<const sockaddr_in *>(address)->sin_addr.s_addr),
           std::clamp(static_cast<int>(entry->OnLinkPrefixLength), 0, 32)});
    }
  }
  return result;
}

// Needs the lock on state_mutex
const std::vector<local_network> &get_local_networks() {
  const auto now = std::chrono::steady_clock::now();
  if (!current.local_read ||
      now - *current.local_read > LOCAL_ADDRESS_LIFETIME) {
    current.local = read_local_networks();
    current.local_read = now;
  }
  return current.local;
}

// Set by the owner of a server that players reach through another address
// than the server lists see, such as a proxy
std::vector<fastdl::ipv4_address> read_configured_addresses() {
  std::vector<fastdl::ipv4_address> result;
  const std::string configured{
      game::get_dvar_string("sv_publicAddress").value_or("")};
  for (const std::string &entry : utils::string::split(configured, ' ')) {
    if (const std::optional<fastdl::ipv4_address> address = parse_ipv4(entry)) {
      result.push_back(*address);
    }
  }
  return result;
}

bool is_private_list(const game::net::netadr_t &sender) {
  return std::ranges::any_of(server_list::get_private_masters(),
                             [&sender](const game::net::netadr_t &list) {
                               return sender.addr == list.addr &&
                                      sender.port == list.port;
                             });
}

// "<challenge> <address>", from a list that has just listed us
void receive_listed(const game::net::netadr_t &sender,
                    const network::data_view &data, game::LocalClientNum_t) {
  if (!is_private_list(sender)) {
    return;
  }
  const std::string text{reinterpret_cast<const char *>(data.data()),
                         data.size()};
  const size_t split = text.find(' ');
  if (split == std::string::npos) {
    return;
  }
  const std::string challenge = text.substr(0, split);
  const std::optional<fastdl::ipv4_address> address =
      parse_ipv4(text.substr(split + 1));
  if (challenge.empty() || !address || is_local(*address)) {
    return;
  }

  const auto now = std::chrono::steady_clock::now();
  const std::scoped_lock lock(state_mutex);
  // Only the list knows the challenge it sent, so nobody else can tell us
  // that their address is ours
  const bool asked =
      std::ranges::any_of(current.challenges, [&](const list_challenge &entry) {
        return entry.challenge == challenge && entry.list.addr == sender.addr &&
               entry.list.port == sender.port &&
               now - entry.asked <= LIST_CHALLENGE_LIFETIME;
      });
  if (!asked || std::ranges::contains(current.learned, *address)) {
    return;
  }
  if (current.learned.size() >= MAX_LEARNED_ADDRESSES) {
    current.learned.erase(current.learned.begin());
  }
  current.learned.push_back(*address);
}
} // namespace

verdict check(const game::net::netadr_t &address) {
  if (!network::is_ip_address(address)) {
    return verdict::ours;
  }
  const fastdl::ipv4_address wanted = to_ipv4(address);
  // Players on our own network, or on a VPN with us
  if (is_local(wanted)) {
    return verdict::ours;
  }

  std::vector<fastdl::ipv4_address> known = read_configured_addresses();
  // What the router says friends reach our own matches at
  if (const std::optional<fastdl::ipv4_address> hosted =
          parse_ipv4(upnp::external_endpoint())) {
    known.push_back(*hosted);
  }
  {
    const std::scoped_lock lock(state_mutex);
    for (const local_network &network : get_local_networks()) {
      known.push_back(network.address);
    }
    known.insert(known.end(), current.learned.begin(), current.learned.end());
  }

  if (std::ranges::contains(known, wanted)) {
    return verdict::ours;
  }
  const bool knows_internet_address = std::ranges::any_of(
      known, [](const fastdl::ipv4_address entry) { return !is_local(entry); });
  return knows_internet_address ? verdict::not_ours : verdict::unknown;
}

bool is_on_local_network(const game::net::netadr_t &address) {
  if (!network::is_ip_address(address)) {
    return true;
  }
  const fastdl::ipv4_address wanted = to_ipv4(address);
  if (is_local(wanted)) {
    return true;
  }
  // A VPN can hand out addresses that look like the internet's
  const std::scoped_lock lock(state_mutex);
  return std::ranges::any_of(
      get_local_networks(), [wanted](const local_network &network) {
        return network.prefix_length >= 8 &&
               fastdl::ipv4_block{network.address, network.prefix_length}
                   .contains(wanted);
      });
}

void note_list_challenge(const game::net::netadr_t &list,
                         const std::string_view challenge) {
  if (challenge.empty() || challenge.size() > 64 || !is_private_list(list)) {
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  const std::scoped_lock lock(state_mutex);
  std::erase_if(current.challenges, [&](const list_challenge &entry) {
    return now - entry.asked > LIST_CHALLENGE_LIFETIME;
  });
  if (current.challenges.size() < MAX_LIST_CHALLENGES) {
    current.challenges.push_back({list, std::string(challenge), now});
  }
}

struct component final : generic_component {
  DEFINE_COMPONENT_NAME("own_address");

  void post_unpack() override {
    scheduler::once(
        [] {
          game::register_dvar_string(
              "sv_publicAddress", "", game::dvarFlags_e::NONE,
              "The internet addresses players join this server at, separated "
              "by spaces. Only needed if they aren't the one the server "
              "lists show");
        },
        scheduler::pipeline::main);

    network::on("listed", receive_listed);
  }
};
} // namespace own_address

REGISTER_COMPONENT(own_address::component)
