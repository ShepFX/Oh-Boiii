#pragma once

#include <free_run/scores.hpp>

// The Free Run leaderboards, one for each course
namespace free_run {
// These wait for the server, up to about 2 seconds. Nothing if it can't be
// reached
std::optional<page> get_top(int board, int first_rank, size_t count);
std::optional<page> get_players(int board, const std::vector<uint64_t> &ids);

// The boards don't tell other players' IDs, so the game's menus get the board
// key as one. It is as unique
uint64_t get_row_id(const std::string &player,
                    const std::vector<uint64_t> &known_ids);
// Whether an ID came from get_row_id and isn't a real one
bool is_row_id(uint64_t id);
} // namespace free_run
