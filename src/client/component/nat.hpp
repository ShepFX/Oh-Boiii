#pragma once

#include <game/game.hpp>

#include <friends/lookup.hpp>

#include <functional>
#include <string>
#include <vector>

namespace nat {
using friend_presence = friend_lookup::presence;

using lookup_callback = std::function<void(std::vector<friend_presence>)>;

std::string get_host_token();
std::string get_host_endpoint();
void begin_join(const std::string &token, const std::string &fallback_address,
                uint64_t friend_id);
bool set_open_to_friends(bool enabled);
// Stops the token that friends already have from working for new joins
void renew_party_token();
std::string joinable_lobby();
void join_match_lobby(const game::net::netadr_t &host,
                      std::function<void()> fallback);
bool is_lobby_peer(const game::net::netadr_t &address);
// The host of the party or match lobby we joined, whose lead we follow
bool is_lobby_leader(const game::net::netadr_t &address);
std::vector<game::net::netadr_t> get_lobby_peers();
bool has_party_lobby();
bool in_game_lobby_of(const game::net::netadr_t &host);
// Someone else's party or match lobby, but not that of a dedicated server
bool in_friends_lobby();
void join_server_lobby(const game::net::netadr_t &server);
void leave_server_lobby();
bool has_party_members();
// Anyone who comes along when we join a server
bool has_followers();
void send_party_to_server(const game::net::netadr_t &server);
bool is_rendezvous(const game::net::netadr_t &address);
void send_invite(uint64_t steam_id, const std::string &sender_name);
void refresh_friends(const std::vector<uint64_t> &steam_ids,
                     lookup_callback callback);
} // namespace nat
