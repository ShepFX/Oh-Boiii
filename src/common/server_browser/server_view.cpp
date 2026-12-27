#include "server_view.hpp"

#include <algorithm>
#include <charconv>
#include <ranges>
#include <tuple>
#include <utility>

namespace server_browser {
namespace {
std::string to_lower(std::string text) {
  for (char &c : text) {
    if (c >= 'A' && c <= 'Z') {
      c = static_cast<char>(c - 'A' + 'a');
    }
  }
  return text;
}

// The game's color codes run from ^0 to ^;
bool is_color_code(const std::string_view text, const size_t index) {
  return text[index] == '^' && index + 1 < text.size() &&
         text[index + 1] >= '0' && text[index + 1] <= ';';
}

std::string normalize(const std::string_view text) {
  return to_lower(strip_colors(text));
}

std::string find_name(const display_names &names, const std::string &id) {
  const auto name = names.find(id);
  return name == names.end() || name->second.empty() ? id : name->second;
}

bool passes(const choice wanted, const bool value) {
  return wanted == choice::any || (wanted == choice::yes) == value;
}

bool passes(const player_filter wanted, const server &server) {
  // Servers drop bots to make room for players
  const bool space = server.players < server.max_players;
  switch (wanted) {
  case player_filter::has_players:
    return server.players > 0;
  case player_filter::has_players_and_space:
    return server.players > 0 && space;
  case player_filter::has_space:
    return space;
  case player_filter::empty:
    return server.players <= 0;
  default:
    return true;
  }
}

// Every word has to be there somewhere, and none of those after a minus
bool matches_search(const server &server, const std::string &search,
                    const names &names) {
  if (search.empty()) {
    return true;
  }
  const std::string text = normalize(
      server.name + '\n' + names.map(server.map) + '\n' + server.map + '\n' +
      names.gametype(server.gametype) + '\n' + server.gametype + '\n' +
      server.mod + '\n' + server.description + '\n' + server.address);
  for (const auto part : std::views::split(to_lower(search), ' ')) {
    std::string_view word(part.begin(), part.end());
    const bool exclude = word.size() > 1 && word.front() == '-';
    if (exclude) {
      word.remove_prefix(1);
    }
    if (!word.empty() && text.contains(word) == exclude) {
      return false;
    }
  }
  return true;
}

std::string text_key(const server &server, const column by,
                     const names &names) {
  switch (by) {
  case column::name:
    return normalize(server.name);
  case column::map:
    return normalize(names.map(server.map));
  case column::gametype:
    return normalize(names.gametype(server.gametype));
  default:
    return {};
  }
}

int32_t number_key(const server &server, const column by) {
  switch (by) {
  case column::gametype:
    // The browser shows the round there for zombies
    return server.kind == game_kind::zombies ? server.round : 0;
  case column::players:
    return server.players;
  case column::ping:
    return server.ping;
  default:
    return 0;
  }
}

template <typename T> T read_number(const std::string_view text) {
  int32_t value{};
  std::from_chars(text.data(), text.data() + text.size(), value);
  if constexpr (std::is_enum_v<T>) {
    return value >= 0 && value < static_cast<int32_t>(T::count)
               ? static_cast<T>(value)
               : T{};
  } else {
    return std::max(value, 0);
  }
}
} // namespace

int32_t filters::active_count() const {
  return static_cast<int32_t>(players != player_filter::any) +
         static_cast<int32_t>(max_ping > 0) +
         static_cast<int32_t>(password != choice::any) +
         static_cast<int32_t>(hardcore != choice::any) +
         static_cast<int32_t>(dedicated != choice::any) +
         static_cast<int32_t>(!gametype.empty()) +
         static_cast<int32_t>(!map.empty()) +
         static_cast<int32_t>(!mod.empty());
}

std::string names::map(const std::string &id) const {
  return find_name(maps, id);
}

std::string names::gametype(const std::string &id) const {
  return find_name(gametypes, id);
}

std::string strip_colors(const std::string_view text) {
  std::string result;
  result.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    if (is_color_code(text, i)) {
      ++i;
    } else {
      result.push_back(text[i]);
    }
  }
  return result;
}

std::string clean_text(const std::string_view text, const size_t max_length) {
  std::string result;
  for (size_t i = 0; i < text.size() && result.size() < max_length; ++i) {
    const char c = text[i];
    if (is_color_code(text, i)) {
      // Whole or not at all
      if (result.size() + 2 > max_length) {
        break;
      }
      result.append(text.substr(i, 2));
      ++i;
    } else if (static_cast<unsigned char>(c) >= ' ' && c != '^' && c != '$' &&
               c != '{' && c != '}') {
      result.push_back(c);
    }
  }
  return result;
}

bool is_on_tab(const server &server, const query &query) {
  return query.kinds.empty() ||
         (server.online && query.kinds.contains(server.kind));
}

bool matches(const server &server, const query &query, const names &names) {
  if (!is_on_tab(server, query) ||
      !matches_search(server, query.search, names)) {
    return false;
  }
  const filters &filter = query.filter;
  // Nothing is known about a server that hasn't answered
  if (!server.online) {
    return filter.active_count() == 0;
  }
  return passes(filter.players, server) &&
         (filter.max_ping <= 0 || server.ping <= filter.max_ping) &&
         passes(filter.password, server.password) &&
         passes(filter.hardcore, server.hardcore) &&
         passes(filter.dedicated, server.dedicated) &&
         (filter.gametype.empty() || server.gametype == filter.gametype) &&
         (filter.map.empty() || server.map == filter.map) &&
         (filter.mod.empty() ||
          (filter.mod == NO_MOD ? server.mod.empty()
                                : server.mod == filter.mod));
}

std::vector<const server *>
build_view(const std::vector<const server *> &servers, const query &query,
           const names &names, const std::vector<std::string> &previous_order) {
  std::unordered_map<std::string_view, size_t> places;
  for (const std::string &address : previous_order) {
    places.emplace(address, places.size());
  }

  struct row {
    const server *item;
    size_t place;
    std::string text;
    int32_t number;
  };
  std::vector<row> rows;
  for (const server *item : servers) {
    if (matches(*item, query, names)) {
      const auto place = places.find(item->address);
      rows.push_back({item,
                      place == places.end() ? places.size() : place->second,
                      text_key(*item, query.sort.by, names),
                      number_key(*item, query.sort.by)});
    }
  }

  const bool descending = query.sort.descending;
  std::ranges::sort(rows, [&](const row &a, const row &b) {
    if (a.place != b.place) {
      return a.place < b.place;
    }
    // Servers that haven't answered go last either way
    if (a.item->online != b.item->online) {
      return a.item->online;
    }
    const auto order =
        std::tie(a.text, a.number) <=> std::tie(b.text, b.number);
    if (order != 0) {
      return descending ? order > 0 : order < 0;
    }
    return std::tie(a.item->ping, a.item->address) <
           std::tie(b.item->ping, b.item->address);
  });

  std::vector<const server *> result;
  result.reserve(rows.size());
  for (const row &row : rows) {
    result.push_back(row.item);
  }
  return result;
}

std::vector<facet_option>
list_options(const std::vector<const server *> &servers, const query &query,
             const names &names, const facet facet) {
  server_browser::query others = query;
  std::string &chosen = facet == facet::gametype ? others.filter.gametype
                        : facet == facet::map    ? others.filter.map
                                                 : others.filter.mod;
  const std::string current = std::exchange(chosen, {});

  int32_t total = 0;
  std::unordered_map<std::string, int32_t> counts;
  for (const server *item : servers) {
    if (!item->online || !matches(*item, others, names)) {
      continue;
    }
    ++total;
    const std::string &value = facet == facet::gametype ? item->gametype
                               : facet == facet::map    ? item->map
                                                        : item->mod;
    ++counts[value.empty() ? std::string(NO_MOD) : value];
  }
  // Keeps what's chosen in the list, even with no servers left
  if (!current.empty()) {
    counts.try_emplace(current, 0);
  }

  std::vector<facet_option> options;
  options.reserve(counts.size() + 1);
  for (const auto &[value, count] : counts) {
    std::string label = value == NO_MOD            ? "No mod"
                        : facet == facet::gametype ? names.gametype(value)
                        : facet == facet::map      ? names.map(value)
                                                   : value;
    options.push_back({value, strip_colors(label), count});
  }
  std::ranges::sort(options, [](const facet_option &a, const facet_option &b) {
    if (a.servers != b.servers) {
      return a.servers > b.servers;
    }
    return std::tie(a.label, a.value) < std::tie(b.label, b.value);
  });
  options.insert(options.begin(), {{}, "Any", total});
  return options;
}

std::string save(const filters &filters, const sorting &sorting) {
  const auto number = [](const auto value) {
    return std::to_string(static_cast<int32_t>(value)) + '\n';
  };
  // The names come from servers, but can't hold a line break
  return number(filters.players) + number(filters.max_ping) +
         number(filters.password) + number(filters.hardcore) +
         number(filters.dedicated) + number(sorting.by) +
         number(sorting.descending) + filters.gametype + '\n' + filters.map +
         '\n' + filters.mod;
}

void load(const std::string_view text, filters &filters, sorting &sorting) {
  std::vector<std::string_view> lines;
  for (const auto line : std::views::split(text, '\n')) {
    lines.emplace_back(line.begin(), line.end());
  }
  if (lines.size() != 10) {
    return;
  }
  filters.players = read_number<player_filter>(lines[0]);
  filters.max_ping = read_number<int32_t>(lines[1]);
  filters.password = read_number<choice>(lines[2]);
  filters.hardcore = read_number<choice>(lines[3]);
  filters.dedicated = read_number<choice>(lines[4]);
  sorting.by = read_number<column>(lines[5]);
  sorting.descending = lines[6] == "1";
  filters.gametype = lines[7];
  filters.map = lines[8];
  filters.mod = lines[9];
}
} // namespace server_browser
