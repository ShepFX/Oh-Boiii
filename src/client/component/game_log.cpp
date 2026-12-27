#include <std_include.hpp>

#include <cstdarg>
#include <cstdint>
#include <loader/component_loader.hpp>

#include <game/utils.hpp>

#include "game_log.hpp"
#include "sv.hpp"

#include <utils/hook.hpp>
#include <utils/io.hpp>
#include <utils/string.hpp>

namespace game_log {
namespace {
void g_scr_log_print() {
  char string[1024]{};
  std::size_t i_string_len = 0;

  const auto i_num_parms =
      game::scr::Scr_GetNumParam(game::scr::SCRIPTINSTANCE_SERVER);
  for (std::uint32_t i = 0; i < i_num_parms; ++i) {
    const auto *psz_token =
        game::scr::Scr_GetString(game::scr::SCRIPTINSTANCE_SERVER, i);
    const auto i_token_len = std::strlen(psz_token);

    i_string_len += i_token_len;
    if (i_string_len >= sizeof(string)) {
      // Do not overflow the buffer
      break;
    }

    strncat_s(string, psz_token, _TRUNCATE);
  }

  // Only print if string length > 0
  if (i_string_len > 0) {
    game::G_LogPrintf("%s", string);
  }
}

inline const char *get_g_log_val() {
  if (*game::g_log) {
    return game::g_log->get_cstring();
  }

  return nullptr;
}

void g_log_printf_stub(const char *fmt, ...) {
  char va_buffer[0x400] = {0};

  va_list ap;
  va_start(ap, fmt);
  vsnprintf_s(va_buffer, _TRUNCATE, fmt, ap);
  va_end(ap);

  const char *g_log_val = get_g_log_val();
  const char *file = g_log_val ? g_log_val : "games_mp.log";
  const int32_t time = *game::level::level_time / 1000;

  utils::io::write_file(file,
                        utils::string::va("%3i:%i%i %s", time / 60,
                                          time % 60 / 10, time % 60 % 10,
                                          va_buffer),
                        true);
}

// Tools split a line on semicolons, and act on chat commands they read in the
// log. So a player's text must not be able to end its field, or start a line of
// its own that looks like it came from someone else
std::string clean_field(const std::string_view text) {
  std::string result;
  for (const char c : text) {
    if (static_cast<unsigned char>(c) >= 0x20) {
      result += c == ';' ? ',' : c;
    }
  }
  return result;
}

// The game logs the name with the clan tag, and team messages as if everyone
// could read them
void log_chat([[maybe_unused]] const char *fmt, const int32_t mode,
              const uint64_t xuid, const game::ClientNum_t client_num,
              const char *name, const char *text) {
  constexpr int32_t TEAM_CHAT = 1;

  const game::sv::client_s *client = sv::get_client(client_num);

  game::G_LogPrintf("%s;%d;%s;%d;%s;%s\n",
                    mode == TEAM_CHAT ? "chatteam" : "chat", mode,
                    client ? get_player_id(*client, client_num).c_str()
                           : utils::string::va("%llx", xuid),
                    static_cast<int32_t>(client_num),
                    client ? get_player_name(*client).c_str() : name,
                    clean_field(text).c_str());
}

// The game writes "map x; gametype y;", which tools don't see as the start of a
// match because of the semicolons. This is how other Call of Duty games log it
int32_t format_init_game(char *buffer, const int32_t size,
                         [[maybe_unused]] const char *fmt, const char *map,
                         const char *gametype) {
  return _snprintf_s(buffer, size, _TRUNCATE,
                     "InitGame: \\mapname\\%s\\g_gametype\\%s\n", map,
                     gametype);
}

// The game only prints this to the console, but admin tools read the end of a
// match from the log. A fast_restart ends one too, and there free_scripts is 0
void log_shutdown_game(const game::consoleChannel_e channel,
                       const game::consoleLabel label, const char *fmt,
                       const int32_t free_scripts) {
  game::com::Com_Printf(channel, label, fmt, free_scripts);
  game::G_LogPrintf("ShutdownGame:\n");
}

game::EngineDependentDvar register_g_log_stub() {
  return game::register_dvar_string("g_log", "games_mp.log",
                                    game::dvarFlags_e::NONE, "Log file path");
}
} // namespace

std::string get_player_id(const game::sv::client_s &client,
                          const game::ClientNum_t client_num) {
  // Bots all share this range, and only the last byte tells them apart
  constexpr uint64_t BOT_XUID_MASK = 0xFFFFFFFFFFFFFF00;

  const uint64_t xuid = client.get_xuid();
  if ((xuid & BOT_XUID_MASK) == BOT_XUID_MASK) {
    return "bot" + std::to_string(static_cast<int32_t>(client_num));
  }
  return utils::string::va("%llx", xuid);
}

std::string get_player_name(const game::sv::client_s &client) {
  return clean_field(client.name);
}

class component final : public server_component {
  DEFINE_COMPONENT_NAME("game_log");

public:
  void post_unpack() override {
    // Fix format string vulnerability & make it work
    utils::hook::jump(0x1402D9300_g, g_scr_log_print);
    utils::hook::jump(0x1402A7BB0_g, g_log_printf_stub);

    utils::hook::call(0x1402A82D6_g, register_g_log_stub);

    // G_InitGame: because we changed the dvar g_log from a bool dvar to a
    // string dvar we need to skip a bunch of related code to force it
    utils::hook::jump(0x1402AC00E_g, 0x1402AC061_g, true);

    utils::hook::call(0x1402AC095_g, format_init_game);
    utils::hook::call(0x140298F9F_g, log_chat);
    utils::hook::call(0x1402ADDFF_g, log_shutdown_game);
  }
};
} // namespace game_log

REGISTER_COMPONENT(game_log::component)
