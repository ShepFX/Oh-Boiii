#include <std_include.hpp>

#include "chat.hpp"
#include <loader/component_loader.hpp>

#include <game/utils.hpp>

#include <game/impl/game/game.hpp>

#include <utils/hook.hpp>
#include <utils/string.hpp>

#include "client_command.hpp"
#include "command.hpp"
#include "console_command.hpp"
#include "scheduler.hpp"
#include "sv.hpp"

#include <atomic>
#include <charconv>

namespace chat {
namespace {
game::EngineDependentDvar g_deadChat;
game::EngineDependentDvar sv_sayname;

constexpr const char *DEFAULT_SAY_NAME = "Server";
// The game keeps names in 32 bytes
constexpr size_t MAX_SAY_NAME_LENGTH = 31;

game::lobby::AtomicLobbyClientPool<bool> muted_clients{};

std::optional<game::ClientNum_t> parse_client_num(const char *value) {
  const std::string_view text(value);
  std::underlying_type_t<game::ClientNum_t> client_num =
      +game::ClientNum_t::CLIENT_INDEX_0;
  const auto [ptr, error] =
      std::from_chars(text.data(), text.data() + text.size(), client_num);

  return game::validate(static_cast<game::ClientNum_t>(client_num)) &&
                 error == std::errc() && ptr == text.data() + text.size()
             ? std::optional(static_cast<game::ClientNum_t>(client_num))
             : std::nullopt;
}

bool is_muted(const game::level::gentity_s *ent) {
  if (ent == nullptr) {
    return false;
  }

  const game::ClientNum_t client_num =
      static_cast<game::ClientNum_t>(ent->s.number);
  return game::validate(client_num) &&
         muted_clients[client_num].load(std::memory_order_relaxed);
}

template <const bool Toggle> void toggle_mute(const command::params &params) {
  constexpr const char *COMMAND_NAME = Toggle ? "muteclient" : "unmuteclient";
  constexpr const char *STATUS_STR = Toggle ? "muted" : "unmuted";
  if (params.size() != 2) {
    printf("Usage: %s <client number>\n", COMMAND_NAME);
    return;
  }

  const std::optional<game::ClientNum_t> client_num =
      parse_client_num(params[1]);
  if (!client_num.has_value() || !game::validate(client_num.value())) {
    printf("Invalid client number. Expected a value from 0 to %d.\n",
           game::CLIENT_INDEX_COUNT - 1);
    return;
  }

  if constexpr (Toggle) {
    if (!game::access_connected_client(*client_num,
                                       [](game::sv::client_s &) {})) {
      printf("Client %d is not connected.\n", *client_num);
      return;
    }
  }

  muted_clients[*client_num].store(Toggle, std::memory_order_relaxed);
  printf("Client %d is now %s.\n", *client_num, STATUS_STR);
}

void notify_chat(game::level::gentity_s *ent, const char *text) {
  if (static_cast<unsigned char>(text[0]) < 0x20 && text[0] != '\0') {
    ++text;
  }
  game::scr::Scr_AddString(game::scr::SCRIPTINSTANCE_SERVER, text);
  game::scr::Scr_Notify_Canon(ent, game::CanonHash("chat"), 1);
}

void cmd_say_f(game::level::gentity_s *ent, const command::params_sv &params) {
  if (params.size() <= 1) {
    return;
  }

  int32_t mode = 0;
  if (params[0] == "say_team"s) {
    mode = 1;
  }

  const std::string p = params.join(1);
  notify_chat(ent, p.data());

  if (!is_muted(ent)) {
    const std::string chat_message = std::to_string(mode) + " " + p;
    game::G_Chat(ent, chat_message.data());
  }
}

utils::hook::detour g_say_hook;
void g_say_stub(game::level::gentity_s *ent, game::level::gentity_s *target,
                const int32_t mode, const char *text) {
  if (ent && text) {
    notify_chat(ent, text);
  }
  g_say_hook.invoke(ent, target, mode, text);
}

utils::hook::detour g_chat_hook;
void g_chat_stub(game::level::gentity_s *ent, const char *text) {
  if (ent && text && text[0] && text[1] == ' ') {
    notify_chat(ent, text + 2);
  }
  g_chat_hook.invoke(ent, text);
}

void cmd_chat_f(game::level::gentity_s *ent, const command::params_sv &params) {
  const std::string p = params.join(1);

  // Not a mistake! + 2 is necessary for the GSC script to receive only the
  // actual chat text
  game::scr::Scr_AddString(game::scr::SCRIPTINSTANCE_SERVER, p.data() + 2);
  game::scr::Scr_Notify_Canon(ent, game::CanonHash(params[0]), 1);

  if (!is_muted(ent)) {
    game::G_Chat(ent, p.data());
  }
}

uint64_t *divert_xuid_to_client_num_stub(int /*unused*/,
                                         const game::ClientNum_t client_num,
                                         int /*unused*/) {
  thread_local uint64_t value;
  // zero xuid is invalid, so increase the clientnum to prevent 0 values
  value = static_cast<uint64_t>(client_num) + 1;
  return &value;
}

// Makes a server's chat name safe to send and to show. Both sides use it, as a
// player's game can't rely on what a server sends
std::string clean_say_name(const std::string_view value) {
  constexpr std::string_view COLOR_RESET = "^7";

  std::string name;
  for (const char c : value) {
    if (static_cast<unsigned char>(c) >= 0x20 && c != 0x7F && c != '"' &&
        c != '\\' && c != '%') {
      name += c;
    }
  }

  // Leaves room for the color reset, and doesn't cut a UTF-8 character in half
  constexpr size_t MAX_LENGTH = MAX_SAY_NAME_LENGTH - COLOR_RESET.size();
  if (name.size() > MAX_LENGTH) {
    size_t length = MAX_LENGTH;
    while (length > 0 &&
           (static_cast<unsigned char>(name[length]) & 0xC0) == 0x80) {
      --length;
    }
    name.resize(length);
  }
  while (name.ends_with('^') || name.ends_with(' ')) {
    name.pop_back();
  }

  // Keeps the name's color out of the message behind it
  if (name.contains('^') && !name.ends_with(COLOR_RESET)) {
    name += COLOR_RESET;
  }

  return name.empty() ? DEFAULT_SAY_NAME : name;
}

std::string get_say_name() {
  const char *value = sv_sayname ? sv_sayname.get_cstring() : nullptr;
  return clean_say_name(value ? value : "");
}

// Players' games look the name up in their own sv_sayname. Commands arrive in
// order, so sending it ahead of the message covers new players, map changes and
// a changed name
void send_say_name(const game::ClientNum_t client_num) {
  static bool customized = false;

  const std::string name = get_say_name();
  customized = customized || name != DEFAULT_SAY_NAME;
  if (!customized) {
    return;
  }

  game::sv::SV_GameSendServerCommand(
      client_num, game::net::svscmd_type::CAN_IGNORE,
      utils::string::va("%c sv_sayname \"%s\"",
                        game::sv::ReliableCommand::RESERVED_UNUSED_UNDERSCORE,
                        name.data()));
}

void send_chat_message(game::ClientNum_t client_num, const std::string &text) {
  send_say_name(client_num);
  game::sv::SV_GameSendServerCommand(
      client_num, game::net::svscmd_type::CAN_IGNORE,
      utils::string::va("v \"%Iu %d %d %s\"", -1, 0, 0, text.data()));
}

// This function has probably a different name
void g_say_to_stub(utils::hook::assembler &a) {
  const asmjit::Label no_dead_chat = a.get().new_label();

  // game's code
  a.get().mov(rax, qword_ptr(rbx));

  a.get().push(rax);

  a.get().mov(rax, qword_ptr(reinterpret_cast<std::uintptr_t>(&g_deadChat)));
  a.get().mov(al, byte_ptr(rax, 0x28)); // dvar_t.current.value.enabled
  a.get().test(al, al);

  a.get().pop(rax);

  a.get().je(no_dead_chat);

  a.jmp(0x140299061_g);

  a.get().bind(no_dead_chat);
  a.get().cmp(dword_ptr(rax, 0x16AE0), 0x0); // game's code
  a.jmp(0x14029905B_g);
}

void cl_handle_chat(char *dest, size_t dest_size, const char *src) {
  game::I_strcpy(dest, dest_size, src);
  printf("%s\n", dest);
}
} // namespace

const char *get_client_name(const uint64_t xuid) {
  if (xuid == 0 || xuid == 0xFFFFFFFF || xuid == 0xFFFFFFFFFFFFFFFF) {
    return utils::string::va("%s", get_say_name().data());
  }

  if (xuid > 0 && xuid < 19 && !game::is_server()) {
    char buffer[256]{};
    game::cl::CL_GetClientName(game::LOCAL_CLIENT_0, static_cast<int>(xuid - 1),
                               buffer, sizeof(buffer), true);
    std::string name(buffer);
    const size_t pipe = name.find('|');
    if (pipe != std::string::npos) {
      name = name.substr(0, pipe);
    }
    return utils::string::va("%s", name.c_str());
  }

  return "Server";
}

class component final : public generic_component {
  DEFINE_COMPONENT_NAME("chat");

public:
  void post_unpack() override {
    utils::hook::call(game::select(0x141974B24, 0x14029908A),
                      divert_xuid_to_client_num_stub);

    client_command::register_handler("say", cmd_say_f);
    client_command::register_handler("say_team", cmd_say_f);
    client_command::register_handler("chat", cmd_chat_f);

    if (game::is_server()) {
      // Overwrite say command
      utils::hook::jump(
          0x14052A6C0_g, +[] {
            if (!game::server_running()) {
              printf("Server is not running\n");
              return;
            }

            const command::params params{};
            const std::string text = params.join(1);

            send_chat_message(game::INVALID_CLIENT_INDEX, text);

            printf("%s: %s\n", get_say_name().data(), text.data());
          });

      // Overwrite tell command
      utils::hook::jump(
          0x14052A7E0_g, +[] {
            if (!game::server_running()) {
              printf("Server is not running\n");
              return;
            }

            const command::params params{};
            if (params.size() < 2) {
              return;
            }

            const game::ClientNum_t client =
                static_cast<game::ClientNum_t>(atoi(params[1]));
            const std::string text = params.join(2);

            send_chat_message(client, text);
            printf("Server -> %i: %s\n", client, text.data());
          });

      // Kill say fallback
      utils::hook::set<uint8_t>(0x1402FF987_g, 0xEB);

      console_command::add_console("muteclient", toggle_mute<true>);
      console_command::add_console("unmuteclient", toggle_mute<false>);

      sv::on_removeclient([](game::sv::client_s *client, const char *) {
        const game::ClientNum_t client_num = sv::get_client_num(client);
        if (game::validate(client_num)) {
          muted_clients[client_num].store(false, std::memory_order_relaxed);
        }
      });

      scheduler::once(
          [] {
            sv_sayname = game::register_dvar_string(
                "sv_sayname", DEFAULT_SAY_NAME, game::dvarFlags_e::SERVERINFO,
                "Custom name for server chat messages");
          },
          scheduler::pipeline::main);

      g_deadChat = game::register_dvar_bool(
          "g_deadChat", false, game::dvarFlags_e::NONE,
          "Allow dead players to chat with living players");

      utils::hook::jump(0x140299051_g, utils::hook::assemble(g_say_to_stub));
    } else {
      scheduler::once(
          [] {
            sv_sayname = game::register_dvar_string(
                "sv_sayname", "", game::dvarFlags_e::SERVERINFO,
                "Custom name for server chat messages");
          },
          scheduler::pipeline::main);

      utils::hook::call(game::select(0x141DDDF7F, 0x0), cl_handle_chat);

      g_say_hook.create(game::G_Say.get(), g_say_stub);
      g_chat_hook.create(game::G_Chat.get(), g_chat_stub);
    }
  }
};
} // namespace chat

REGISTER_COMPONENT(chat::component)
