#pragma once

#include <game/game.hpp>

// The engine links its free image slots through the first bytes of each slot.
// Something can still write there after an image is gone, and the next image
// that loads then gets an address that doesn't exist. This keeps a record of
// the free slots outside of them, to notice that and put the list right.
//
// Only the client uses it. All functions need the lock from lock_asset_pools
namespace game::db::xasset::pool::image_slots {
// Reads the engine's list, which has to be intact at that point
void track();

// Takes a slot off the list, or returns null if there's none left
void *take();

// False if the slot must not go on the list: it's free already, or isn't one
bool give_back(const void *slot);

// Goes through the whole list, and puts it right if it's damaged
void check(const std::string &when);

// For when something is wrong, to boiii_players/user/image-slots.log
void log(const std::string &text);
} // namespace game::db::xasset::pool::image_slots
