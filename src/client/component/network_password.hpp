#pragma once

#include <game/game.hpp>

#include <cstdint>
#include <string>
#include <string_view>

namespace network_password {
// What a server that checks the password itself shows instead of its hash
inline constexpr std::string_view SERVER_CHECKS = "1";

uint64_t hash_password(const std::string_view &password);
std::string get_password_hash_string();
bool is_password_set();

// Client: whether a server we asked checks the password itself
void set_server_checks(const game::net::netadr_t &server, bool checks);
// Client: what to send a server that checks. Empty for one that said it
// doesn't, which has no business with it
std::string get_proof(const game::net::netadr_t &server,
                      std::string_view challenge);
// Server: whether a joining player knows the password, if there is one
bool is_right_proof(std::string_view challenge, std::string_view proof);
} // namespace network_password
