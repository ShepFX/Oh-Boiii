#pragma once

#include <game/game.hpp>

#include <string>

namespace game_log {
// Admin tools match log lines to players in the status command, so these give
// the same ID and name that status prints

// The player's xuid in hex, or "bot" and the client number for a bot
std::string get_player_id(const game::sv::client_s &client,
                          game::ClientNum_t client_num);

// The name without the clan tag, which self.name in scripts has in front
std::string get_player_name(const game::sv::client_s &client);
} // namespace game_log
