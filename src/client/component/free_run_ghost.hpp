#pragma once

#include <free_run/ghost.hpp>

// Records the player's Free Runs, and plays a run back as a ghost to race
namespace free_run::ghosts {
using shared_ghost = std::shared_ptr<const ghost>;

void start(int board);
// The run is over. Returns its ghost if it is the player's best one
shared_ghost finish(const run &result);
} // namespace free_run::ghosts
