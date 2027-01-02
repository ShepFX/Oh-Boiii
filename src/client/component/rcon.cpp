#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include "command.hpp"
#include "console.hpp"
#include "network.hpp"
#include "scheduler.hpp"

#include <game/utils.hpp>

#include <utils/guess_limiter.hpp>

namespace rcon {
namespace {
game::EngineDependentDvar rcon_timeout;

std::unordered_map<game::net::netadr_t, int> rate_limit_map;

// IW4MAdmin reads a reply into a buffer of 16384 bytes. On Windows a longer one
// fails, and it then sends the same command again
constexpr size_t MAX_REPLY_SIZE = 16384 - std::string_view("....print ").size();

// Everything after the password, exactly as it was sent. Putting the parsed
// arguments back together would lose the quotes around text with spaces
std::string_view get_command_text(std::string_view data) {
  constexpr std::string_view SPACES = " \t\r\n";

  data = data.substr(0, data.find('\0'));
  data.remove_prefix((std::min)(data.find_first_not_of(SPACES), data.size()));

  if (data.starts_with('"')) {
    data.remove_prefix(1);
    data.remove_prefix((std::min)(data.find('"'), data.size() - 1) + 1);
  } else {
    data.remove_prefix((std::min)(data.find_first_of(SPACES), data.size()));
  }

  data.remove_prefix((std::min)(data.find_first_not_of(SPACES), data.size()));
  return data;
}

void limit_reply(std::string &reply) {
  if (reply.size() <= MAX_REPLY_SIZE) {
    return;
  }

  reply.resize(MAX_REPLY_SIZE);
  if (const size_t line_end = reply.rfind('\n');
      line_end != std::string::npos) {
    reply.resize(line_end + 1);
  }
}

// Takes as long for a wrong guess as for one that's almost right
bool is_same_text(const std::string_view a, const std::string_view b) {
  uint8_t difference = a.size() == b.size() ? 0 : 1;
  for (size_t i = 0; i < b.size(); ++i) {
    difference |= static_cast<uint8_t>((i < a.size() ? a[i] : 0) ^ b[i]);
  }
  return difference == 0;
}

// A command needs no answer to work, so someone guessing can claim a new
// address with every packet. All addresses that never knew the password share
// these guesses. The ones that did know it are left alone
struct stranger_guesses {
  static constexpr double MAX_WRONG = 40.0;
  static constexpr double BACK_PER_SECOND = 10.0;

  double left{MAX_WRONG};
  utils::guess_limiter::clock::time_point updated{};

  bool may_try(const utils::guess_limiter::clock::time_point now) {
    const std::chrono::duration<double> passed = now - this->updated;
    this->updated = now;
    this->left =
        std::min(MAX_WRONG, this->left + passed.count() * BACK_PER_SECOND);
    return this->left >= 1.0;
  }

  void add_wrong() { this->left -= 1.0; }
};

constexpr size_t MAX_KNOWN_ADDRESSES = 256;

// Counts per IP address, as a new port for every guess costs nothing
bool is_right_password(const game::net::netadr_t &sender,
                       const std::string_view given) {
  static utils::guess_limiter limiter;
  static stranger_guesses strangers;
  static std::unordered_set<uint32_t> knew_password;
  static utils::guess_limiter::clock::time_point next_log{};

  // Without a password rcon is off. An empty one must never match
  const std::string_view password = game::get_rcon_password().value_or("");
  const auto now = utils::guess_limiter::clock::now();
  if (password.empty() || !limiter.may_try(sender.addr, now)) {
    return false;
  }
  const bool known = knew_password.contains(sender.addr);
  if (!known && !strangers.may_try(now)) {
    return false;
  }
  if (is_same_text(given, password)) {
    if (!known && knew_password.size() < MAX_KNOWN_ADDRESSES) {
      knew_password.insert(sender.addr);
    }
    return true;
  }

  limiter.add_wrong(sender.addr, now);
  if (!known) {
    strangers.add_wrong();
  }
  if (now >= next_log) {
    next_log = now + 5s;
    printf("[ Rcon ] Wrong password from %s\n", sender.toString().c_str());
  }
  return false;
}

std::optional<std::string>
get_and_validate_rcon_command(const game::net::netadr_t &sender,
                              const std::string &data) {
  const command::params params{data};

  if (params.size() <= 1) {
    return std::nullopt;
  }

  if (!is_right_password(sender, params[0])) {
    return std::nullopt;
  }

  // Some tools wrap the whole command in quotes and escape the ones inside,
  // like IW4MAdmin's EzzBOIII Parser. The game's parser has already undone that
  if (params.size() == 2) {
    return params[1];
  }

  return std::string(get_command_text(data));
}

void rcon_executer(const game::net::netadr_t &target, const std::string &data) {
  const std::optional<std::string> command =
      get_and_validate_rcon_command(target, data);
  if (!command) {
    return;
  }

  std::string console_buffer{};

  // Other threads can print while the command runs, which would mix their lines
  // into the reply
  const std::thread::id rcon_thread = std::this_thread::get_id();
  console::scoped_interceptor _([&](const std::string &text) {
    if (std::this_thread::get_id() == rcon_thread) {
      console_buffer += text;
    }
  });

  game::cmd::Cmd_ExecuteSingleCommand(0, game::CONTROLLER_INDEX_FIRST,
                                      command->data(), true);

  limit_reply(console_buffer);
  network::send(target, "print", console_buffer);
}

// A flood from made-up addresses mustn't make every packet walk a huge list
constexpr size_t MAX_RATE_LIMITED_ADDRESSES = 4096;

bool rate_limit_check(const game::net::netadr_t &address, const int time) {
  const auto found = rate_limit_map.find(address);
  if (found != rate_limit_map.end()) {
    if ((time - found->second) < rcon_timeout.get_int()) {
      return false; // Flooding
    }
    found->second = time;
    return true;
  }

  if (rate_limit_map.size() >= MAX_RATE_LIMITED_ADDRESSES) {
    rate_limit_map.clear();
  }
  rate_limit_map[address] = time;
  return true;
}

void rate_limit_cleanup(const int time) {
  static int last_cleanup = 0;
  if (time - last_cleanup >= 0 &&
      time - last_cleanup < rcon_timeout.get_int()) {
    return;
  }
  last_cleanup = time;

  for (auto i = rate_limit_map.begin(); i != rate_limit_map.end();) {
    // No longer at risk of flooding, remove
    if ((time - i->second) > rcon_timeout.get_int()) {
      i = rate_limit_map.erase(i);
    } else {
      ++i;
    }
  }
}

void rcon_handler(const game::net::netadr_t &target,
                  const network::data_view &data,
                  game::LocalClientNum_t clientNum) {
  const int32_t time = game::sys::Sys_Milliseconds();
  if (!rate_limit_check(target, time)) {
    return;
  }

  rate_limit_cleanup(time);

  const std::string str_data =
      std::string(reinterpret_cast<const char *>(data.data()), data.size());
  scheduler::once(
      [target, s = std::move(str_data)] { rcon_executer(target, s); },
      scheduler::pipeline::main);
}
} // namespace

struct component final : server_component {
  DEFINE_COMPONENT_NAME("rcon");

  void post_unpack() override {
    network::on("rcon", rcon_handler);
    rcon_timeout = game::register_dvar_int("rcon_timeout", 500, 100, 10000,
                                           game::dvarFlags_e::NONE, "");
  }
};
} // namespace rcon

REGISTER_COMPONENT(rcon::component)
