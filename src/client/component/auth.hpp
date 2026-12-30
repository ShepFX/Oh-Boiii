#pragma once

#include <game/game.hpp>

#include <utils/cryptography.hpp>

namespace auth {
extern game::EngineDependentDvar password;

game::XUID
get_guid(game::ControllerIndex_t controllerIndex = game::CONTROLLER_INDEX_0);
game::XUID get_guid(game::ClientNum_t client_num);
game::XUID get_client_guid(
    game::ControllerIndex_t controllerIndex = game::CONTROLLER_INDEX_0);
std::string get_machine_guid();
// The key that this player's ID is made from
const utils::cryptography::ecc::key &get_client_key();
void clear_stored_guids();
void clear_stored_challenge();
bool send_fragmented_connect_packet(game::ControllerIndex_t controllerIndex,
                                    game::net::netsrc_t sock,
                                    const game::net::netadr_t *adr,
                                    const char *data, int length);

// Puts back the ID a player proved when they joined, if their game changed it
void keep_proven_xuid(game::sv::client_s *client);
} // namespace auth
