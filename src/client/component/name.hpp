#pragma once
#include <game/game.hpp>
#include <optional>
#include <string>

namespace name {
// The most the launcher and the menus let a player type
constexpr size_t max_typed_name_length = 16;

const char *get_player_name();

// The name the player picked, or nothing if they haven't picked one yet
std::optional<std::string> get_chosen_name();
// False if there's nothing usable in it
bool choose_typed_name(const std::string &name);

void set_name_override(game::ClientNum_t client_num, const std::string &name);
void set_clan_abbrev_override(game::ClientNum_t client_num,
                              const std::string &tag);
void clear_name_override(game::ClientNum_t client_num);
void clear_clan_abbrev_override(game::ClientNum_t client_num);
std::optional<std::string> get_name_override(game::ClientNum_t client_num);
std::optional<std::string>
get_clan_abbrev_override(game::ClientNum_t client_num);
} // namespace name
