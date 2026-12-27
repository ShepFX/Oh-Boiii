#pragma once
#include <game/game.hpp>
#include <utils/concurrency.hpp>

#include <unordered_set>
namespace server_list {
std::vector<game::net::netadr_t> get_master_servers();

// The lists that only show an open party's address to the host's friends. The
// ones shared with boiii-free show it to anyone who knows the host's ID
std::vector<game::net::netadr_t> get_private_masters();
std::vector<game::net::netadr_t> get_shared_masters();

// Notes that a list has answered, and says whether all the ones asked now have.
// One list not knowing a player or party doesn't mean another doesn't
bool all_answered(const std::vector<game::net::netadr_t> &asked,
                  std::vector<game::net::netadr_t> &answered,
                  const game::net::netadr_t &master);

using callback =
    std::function<void(bool, const std::unordered_set<game::net::netadr_t> &)>;
using progress_callback =
    std::function<void(const std::unordered_set<game::net::netadr_t> &)>;
// on_progress gets the servers it hasn't had yet as each reply arrives, and
// callback gets all of them at the end
void request_servers(callback callback, progress_callback on_progress = {});

void add_favorite_server(game::net::netadr_t addr);
void remove_favorite_server(game::net::netadr_t addr);
using server_list = std::unordered_set<game::net::netadr_t>;
utils::concurrency::container<server_list> &get_favorite_servers();

// Those added with lan_add
std::vector<game::net::netadr_t> get_lan_servers();

void add_recent_server(game::net::netadr_t addr);
void remove_recent_server(game::net::netadr_t addr);
using recent_list = std::vector<game::net::netadr_t>;
utils::concurrency::container<recent_list> &get_recent_servers();
} // namespace server_list
