#pragma once

#include <free_run/scores.hpp>

// The Free Run leaderboards, one for each course
namespace free_run {
// The course that is being played, 1 to 4, or 0 if it isn't one
int get_board();

// These wait for the server, up to about 2 seconds. Nothing if it can't be
// reached
std::optional<page> get_top(int board, int first_rank, size_t count);
std::optional<page> get_players(int board, const std::vector<uint64_t> &ids);

// The boards don't tell other players' IDs, so the game's menus get the board
// key as one. It is as unique
uint64_t get_row_id(const std::string &player,
                    const std::vector<uint64_t> &known_ids);
// Waits for the server, for as long as the ghost takes to arrive. Nothing if it
// can't be reached or doesn't keep ghosts
std::optional<shared_ghost_file> get_ghost(int board,
                                           const std::string &known_hash);

// Whether an ID came from get_row_id and isn't a real one
bool is_row_id(uint64_t id);
} // namespace free_run
