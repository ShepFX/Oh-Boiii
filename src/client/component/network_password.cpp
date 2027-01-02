#include <std_include.hpp>

#include <game/utils.hpp>
#include <loader/component_loader.hpp>

#include "hash.hpp"
#include "network_password.hpp"
#include "scheduler.hpp"

#include <utils/cryptography.hpp>
#include <utils/hook.hpp>
#include <utils/string.hpp>

namespace network_password {
namespace {
game::EngineDependentDvar net_password_dvar;
// The server we last asked, and whether it wants proof of the password
struct asked_server {
  uint32_t address{};
  uint16_t port{};
  bool checks{};
};
std::mutex asked_mutex;
std::optional<asked_server> last_asked;

std::string stretch(const std::string &password);

// Shows that we know the password, to a server that knows it too. It's tied to
// the challenge, so it is of no use for joining another time
std::string make_proof(const std::string_view challenge,
                       const std::string &password) {
  const std::string key = stretch(password);
  if (key.empty()) {
    return {};
  }
  std::string data = BRAND_NAME ": I know the network password\n";
  data.append(challenge);
  data.append(key);
  return utils::cryptography::sha256::compute(data);
}

// A password is slow to guess from what this gives
std::string stretch(const std::string &password) {
  static std::mutex mutex;
  static std::string last_password;
  static std::string last_key;

  const std::scoped_lock lock(mutex);
  if (last_key.empty() || last_password != password) {
    last_key = utils::cryptography::pbkdf2_sha256::compute(
        password, BRAND_NAME " net_password", 20000, 32);
    last_password = password;
  }
  return last_key;
}

std::string get_password() {
  return std::string(net_password_dvar.get_string().value_or(""));
}
} // namespace

// FNV1a-64 hash
uint64_t hash_password(const std::string_view &password) {

  return ::fnv1a64<14695981039346656037ULL, 1099511628211ULL>(password.data()) &
         0x7FFFFFFFFFFFFFFFULL;
}

// Servers used to show this hash to anyone who asked, and the client did the
// only check. It's only worked out for servers that still do
std::string get_password_hash_string() {
  if (!is_password_set()) {
    return "0";
  }

  const std::string password = get_password();
  const uint64_t hash = hash_password(password);
  return utils::string::va("%llu", hash);
}

void set_server_checks(const game::net::netadr_t &server, const bool checks) {
  const std::scoped_lock lock(asked_mutex);
  last_asked = asked_server{server.addr, server.port, checks};
}

std::string get_proof(const game::net::netadr_t &server,
                      const std::string_view challenge) {
  if (!is_password_set()) {
    return {};
  }
  {
    // A friend's match is joined without asking first, so it gets the proof
    const std::scoped_lock lock(asked_mutex);
    if (last_asked && last_asked->address == server.addr &&
        last_asked->port == server.port && !last_asked->checks) {
      return {};
    }
  }
  return make_proof(challenge, get_password());
}

bool is_right_proof(const std::string_view challenge,
                    const std::string_view proof) {
  if (!is_password_set()) {
    return true;
  }
  const std::string wanted = make_proof(challenge, get_password());
  uint8_t difference = wanted.size() == proof.size() ? 0 : 1;
  for (size_t i = 0; i < wanted.size() && i < proof.size(); ++i) {
    difference |= static_cast<uint8_t>(wanted[i] ^ proof[i]);
  }
  return !wanted.empty() && difference == 0;
}

bool is_password_set() {
  const std::string_view password = net_password_dvar.get_string().value_or("");
  return !password.empty();
}

struct component final : generic_component {
  DEFINE_COMPONENT_NAME("network_password");

  void post_unpack() override {
    scheduler::once(
        [] {
          net_password_dvar = game::register_dvar_string(
              "net_password", "", game::dvarFlags_e::NONE,
              "Network password for private server isolation");
        },
        scheduler::pipeline::main);
  }
};
} // namespace network_password

REGISTER_COMPONENT(network_password::component)
