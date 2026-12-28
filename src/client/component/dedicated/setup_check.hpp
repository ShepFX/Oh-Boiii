#pragma once

namespace dedicated {
// Looks in the game's and the running mod's zone folders, not in usermaps
bool is_map_installed(const std::string &map);
} // namespace dedicated
