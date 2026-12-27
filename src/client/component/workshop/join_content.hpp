#pragma once

#include <component/fastdl.hpp>

#include <functional>
#include <string>
#include <vector>

// Gets what a player needs to join from the Steam Workshop, for servers and
// friends that can't send it themselves
namespace workshop {
enum class join_content {
  // Nothing was missing
  ready,
  // Everything is there now
  downloaded,
  // Cancelled, or it can't be had. The player was told why unless they
  // cancelled it.
  stopped,
};

bool is_installed(const fastdl::server_item &item);
// Call it on the main thread. `done` runs there too, unless another join takes
// this one's place.
void get_missing_content(const std::string &title,
                         std::vector<fastdl::server_item> items,
                         std::function<void(join_content)> done);
void stop_join_download();
} // namespace workshop
