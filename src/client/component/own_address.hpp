#pragma once

#include <game/game.hpp>

#include <string_view>

namespace own_address {
enum class verdict {
  ours,
  not_ours,
  // Nothing says which internet address this PC's matches have
  unknown,
};

// Whether an address a player says they joined at leads to this PC
verdict check(const game::net::netadr_t &address);

// Whether the address is on a home or company network, or on a VPN, that
// this PC is on as well
bool is_on_local_network(const game::net::netadr_t &address);

// A server list asked for our info with this challenge. Once it lists us, it
// says which address it saw us at
void note_list_challenge(const game::net::netadr_t &list,
                         std::string_view challenge);
} // namespace own_address
