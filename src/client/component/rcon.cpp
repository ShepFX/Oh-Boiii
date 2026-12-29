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

// Counts per IP address, as a new port for every guess costs nothing
bool is_right_password(const game::net::netadr_t &sender,
                       const std::string_view given) {
  static utils::guess_limiter limiter;
  static utils::guess_limiter::clock::time_point next_log{};

  // Without a password rcon is off. An empty one must never match
  const std::string_view password = game::get_rcon_password().value_or("");
  const auto now = utils::guess_limiter::clock::now();
  if (password.empty() || !limiter.may_try(sender.addr, now)) {
    return false;
  }
  if (given == password) {
    return true;
  }

  limiter.add_wrong(sender.addr, now);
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

bool rate_limit_check(const game::net::netadr_t &address, const int time) {
  const auto last_time = rate_limit_map[address];

  if (last_time && (time - last_time) < rcon_timeout.get_int()) {
    return false; // Flooding
  }

  rate_limit_map[address] = time;
  return true;
}

void rate_limit_cleanup(const int time) {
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
