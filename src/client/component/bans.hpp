#pragma once

#include <game/game.hpp>

#include <optional>
#include <string>
#include <string_view>

namespace bans {
// Client: what the server being joined said about hardware IDs
void set_server_offer(const game::net::netadr_t &server,
                      std::string_view offer);
// Client: this PC's ID, encrypted to the server. Empty if it didn't ask
std::string get_sealed_hardware_id(const game::net::netadr_t &server);

// Server: what to tell clients about hardware IDs. Empty if they're off
std::string get_offer();
// Server: the hardware ID a client sent, if it can be read
std::optional<std::string> open_hardware_id(const std::string &sealed);
// Server: why the player can't join. Empty if they can
std::string get_refusal(game::XUID player_id,
                        const std::optional<std::string> &hardware_id);
// Server: keeps a joining player's hardware ID until they leave, for hwban
void remember_player(game::XUID player_id,
                     const std::optional<std::string> &hardware_id);
} // namespace bans
