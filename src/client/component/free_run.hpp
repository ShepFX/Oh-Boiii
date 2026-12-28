#pragma once

#include <free_run/scores.hpp>

// The Free Run leaderboards, one for each course
namespace free_run {
// These wait for the server, up to about 2 seconds. Nothing if it can't be
// reached
std::optional<page> get_top(int board, int first_rank, size_t count);
std::optional<page> get_players(int board, const std::vector<uint64_t> &ids);
} // namespace free_run
