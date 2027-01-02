#include <std_include.hpp>

#include "workshop.hpp"
#include <loader/component_loader.hpp>

#include <component/lua/ui_scripting.hpp>
#include <component/scheduler.hpp>
#include <component/toast.hpp>

#include <fastdl/content.hpp>
#include <utils/io.hpp>
#include <utils/string.hpp>

#include <rapidjson/document.h>

#include <condition_variable>
#include <set>

namespace workshop {
namespace {
constexpr std::chrono::seconds CACHE_TTL = 3s;
constexpr std::chrono::seconds SIZE_TTL = 60s;

std::mutex cache_mutex;
std::vector<installed_item> cache;
std::chrono::steady_clock::time_point cache_time{};
bool cache_valid = false;

// Measuring a folder means going through all its files, so it's done on a
// thread of its own. A size is 0 until it's known.
std::mutex sizes_mutex;
std::condition_variable size_wanted;
std::set<std::filesystem::path> unmeasured;
struct measured_size {
  uint64_t size{};
  std::chrono::steady_clock::time_point time;
};
std::map<std::filesystem::path, measured_size> sizes;

std::mutex reload_mutex;
std::vector<std::string> finished_in_match;

std::filesystem::path root_for(const game::ZoneType type) {
  return game::get_game_path() / std::format("{}s", game::toString(type));
}

std::filesystem::path steam_root() {
  return game::get_game_path().parent_path().parent_path() / "workshop" /
         "content" / game::APP_ID_STR;
}

std::optional<rapidjson::Document>
read_workshop_json(const std::filesystem::path &dir) {
  for (const std::filesystem::path &file :
       {dir / "workshop.json", dir / "zone" / "workshop.json"}) {
    std::string json;
    rapidjson::Document doc;
    if (utils::io::read_file(file.string(), &json) &&
        !doc.Parse(json.c_str()).HasParseError() && doc.IsObject()) {
      return doc;
    }
  }
  return std::nullopt;
}

std::string json_string(const rapidjson::Document &doc,
                        std::initializer_list<const char *> keys) {
  for (const char *key : keys) {
    const rapidjson::Document::ConstMemberIterator it = doc.FindMember(key);
    if (it != doc.MemberEnd() && it->value.IsString() &&
        it->value.GetStringLength()) {
      return it->value.GetString();
    }
  }
  return {};
}

std::optional<game::ZoneType> detect_kind(const std::filesystem::path &dir) {
  if (const std::optional<rapidjson::Document> doc = read_workshop_json(dir)) {
    const std::optional<game::ZoneType> kind =
        normalize_kind(json_string(*doc, {"Type", "type"}));
    if (kind.has_value())
      return kind.value();
  }

  bool has_map_zone = false;
  std::error_code ec;
  for (const std::filesystem::path &zone_dir : {dir / "zone", dir}) {
    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(zone_dir, ec)) {
      const std::string name =
          utils::string::to_lower(entry.path().filename().string());
      if (name == "mod.ff" || name.ends_with("_mod.ff"))
        return game::ZoneType::MOD;
      has_map_zone |= entry.path().extension() == ".ff" &&
                      (name.starts_with("zm_") || name.starts_with("mp_") ||
                       name.starts_with("cp_"));
    }
  }
  return has_map_zone ? std::optional(game::ZoneType::USERMAP) : std::nullopt;
}

void measure_folders() {
  bool changed = false;
  while (true) {
    std::filesystem::path folder;
    {
      std::unique_lock lock(sizes_mutex);
      if (unmeasured.empty() && std::exchange(changed, false)) {
        lock.unlock();
        // Has the menu show the new sizes
        queue::notify_changed();
        lock.lock();
      }
      size_wanted.wait(lock, [] { return !unmeasured.empty(); });
      folder = std::move(unmeasured.extract(unmeasured.begin()).value());
    }

    uint64_t size = 0;
    try {
      size = compute_folder_size_bytes(folder);
    } catch (const std::exception &) {
      // Most likely just deleted
    }
    const std::lock_guard lock(sizes_mutex);
    measured_size &entry = sizes[folder];
    changed |= entry.size != size;
    entry = {size, std::chrono::steady_clock::now()};
  }
}

uint64_t known_size(const std::filesystem::path &folder) {
  static std::once_flag started;
  std::call_once(started, [] { std::thread(measure_folders).detach(); });

  const std::lock_guard lock(sizes_mutex);
  const auto known = sizes.find(folder);
  if (known == sizes.end() ||
      std::chrono::steady_clock::now() - known->second.time > SIZE_TTL) {
    unmeasured.insert(folder);
    size_wanted.notify_one();
  }
  return known == sizes.end() ? 0 : known->second.size;
}

void scan_root(const std::filesystem::path &root,
               const std::optional<game::ZoneType> type,
               std::vector<installed_item> &items) {
  std::error_code ec;
  for (const std::filesystem::directory_entry &entry :
       std::filesystem::directory_iterator(root, ec)) {
    if (entry.is_directory(ec) && entry.path().extension() != ".deleting" &&
        entry.path().filename() != "usermaps") {
      const std::optional<rapidjson::Document> doc =
          read_workshop_json(entry.path());
      const std::optional<game::ZoneType> detected =
          doc && type ? type : detect_kind(entry.path());
      const std::optional<game::ZoneType> kind =
          type && detected ? type : detected;
      if (kind) {
        installed_item item{};
        item.folder = entry.path().filename().string();
        item.type = *kind;
        item.path = entry.path().generic_string();
        if (doc) {
          item.id = json_string(*doc, {"PublisherID", "PublishedFileId"});
          if (!is_safe_id(item.id)) {
            // The folder's name is used instead
            item.id.clear();
          }
          item.title = json_string(*doc, {"Title", "FolderName"});
          item.description =
              clean_description(json_string(*doc, {"Description"}));
        }
        if (std::ranges::none_of(items, [&](const installed_item &existing) {
              return existing.id == (item.id.empty() ? item.folder : item.id);
            })) {
          if (item.id.empty()) {
            item.id = item.folder;
          }
          if (item.title.empty()) {
            item.title = item.folder;
          }
          items.push_back(std::move(item));
        }
      }
    }
  }
}

void recover_misplaced() {
  const std::filesystem::path misplaced = root_for(game::ZoneType::OFFICIAL);
  std::error_code ec;
  if (!std::filesystem::is_directory(misplaced, ec))
    return;
  for (const std::filesystem::directory_entry &entry :
       std::filesystem::directory_iterator(misplaced, ec)) {
    const std::optional<game::ZoneType> kind = detect_kind(entry.path());
    if (!kind)
      continue;
    const std::filesystem::path target =
        root_for(*kind) / entry.path().filename();
    std::error_code move_ec;
    if (std::filesystem::exists(target, move_ec))
      continue;
    std::filesystem::create_directories(target.parent_path(), move_ec);
    std::filesystem::rename(entry.path(), target, move_ec);
  }
  if (std::filesystem::is_empty(misplaced, ec))
    std::filesystem::remove(misplaced, ec);
}

void invalidate_cache() {
  {
    std::lock_guard lock(cache_mutex);
    cache_valid = false;
  }
  const std::lock_guard lock(sizes_mutex);
  sizes.clear();
}

std::vector<installed_item> find_items() {
  std::lock_guard lock(cache_mutex);
  if (!cache_valid ||
      std::chrono::steady_clock::now() - cache_time > CACHE_TTL) {
    cache.clear();
    recover_misplaced();
    scan_root(root_for(game::ZoneType::MOD), game::ZoneType::MOD, cache);
    scan_root(root_for(game::ZoneType::USERMAP), game::ZoneType::USERMAP,
              cache);
    scan_root(steam_root(), std::nullopt, cache);
    // Last, so the player's own copy is the one that's listed
    for (const game::ZoneType type :
         {game::ZoneType::MOD, game::ZoneType::USERMAP}) {
      scan_root(server_downloads_folder(type), type, cache);
    }
    cache_time = std::chrono::steady_clock::now();
    cache_valid = true;
  }
  return cache;
}

bool is_loaded_by_game(const installed_item &item) {
  const game::ugc::UGCItem *active = item.type == game::ZoneType::MOD
                                         ? game::ugc::active_mod.get()
                                         : game::ugc::active_usermap.get();
  return (active->publisherId[0] && (item.id == active->publisherId ||
                                     item.folder == active->publisherId)) ||
         (active->internalName[0] && item.folder == active->internalName);
}

bool is_in_match() {
  return game::com::Com_IsInGame() && !game::com::Com_IsRunningUILevel();
}

void reload_now() {
  invalidate_cache();
  game::cbuf::Cbuf_AddText(game::LOCAL_CLIENT_0, "userContentReload\n");
}
} // namespace

std::optional<game::ZoneType> normalize_kind(const std::string_view &kind) {
  const std::string k = utils::string::to_lower(std::string(kind));
  if (k.starts_with("map") || k.starts_with("usermap") ||
      k.starts_with("custom map")) {
    return game::ZoneType::USERMAP;
  }
  if (k.find("mod") != std::string::npos) {
    return game::ZoneType::MOD;
  }
  return std::nullopt;
}

std::vector<installed_item> list_installed() {
  std::vector<installed_item> items = find_items();
  for (installed_item &item : items) {
    item.file_size = known_size(item.path);
  }
  return items;
}

std::filesystem::path find_installed(const std::string_view &id) {
  if (id.empty())
    return {};
  for (const installed_item &item : find_items()) {
    if (item.id == id || item.folder == id)
      return item.path;
  }
  if (!is_safe_id(id))
    return {};

  // Called for every catalog row, so stop at the first KB instead of sizing
  // the whole folder
  const auto has_content = [](const std::filesystem::path &folder) {
    std::error_code ec;
    std::uintmax_t total = 0;
    for (std::filesystem::recursive_directory_iterator it(folder, ec), end;
         !ec && it != end; it.increment(ec)) {
      std::error_code file_ec;
      if (!it->is_regular_file(file_ec))
        continue;
      const std::uintmax_t size = it->file_size(file_ec);
      if (!file_ec && (total += size) > 1024)
        return true;
    }
    return false;
  };
  for (const std::filesystem::path &root :
       {root_for(game::ZoneType::USERMAP), root_for(game::ZoneType::MOD),
        steam_root(), server_downloads_folder(game::ZoneType::USERMAP),
        server_downloads_folder(game::ZoneType::MOD)}) {
    if (has_content(root / id))
      return root / id;
  }
  return {};
}

std::filesystem::path find_loaded(const std::string_view &id) {
  const auto is_loaded = [&id](const game::ugc::UGCItem &item) {
    return !id.empty() && item.absolutePathZoneFiles[0] &&
           (id == item.publisherId || id == item.internalName);
  };
  if (is_loaded(*game::ugc::active_mod)) {
    return fastdl::content_root(game::ugc::active_mod->absolutePathZoneFiles);
  }
  if (is_loaded(*game::ugc::active_usermap)) {
    return fastdl::content_root(
        game::ugc::active_usermap->absolutePathZoneFiles);
  }
  return {};
}

std::filesystem::path install_folder(const std::filesystem::path &download,
                                     const std::string_view &id,
                                     game::ZoneType type,
                                     const std::filesystem::path &own_root) {
  const std::filesystem::path existing =
      own_root.empty() ? find_installed(id) : std::filesystem::path{};
  const bool replaces_map =
      existing.parent_path() == root_for(game::ZoneType::USERMAP);
  const bool replaces =
      replaces_map || existing.parent_path() == root_for(game::ZoneType::MOD);

  std::optional<game::ZoneType> kind;
  if (type == game::ZoneType::MOD || type == game::ZoneType::USERMAP)
    kind = type;
  else if (const std::optional<game::ZoneType> detected = detect_kind(download))
    kind = detected;
  else if (replaces)
    kind = replaces_map ? game::ZoneType::USERMAP : game::ZoneType::MOD;
  if (!kind) {
    printf("[ Workshop ] Could not tell whether %s is a mod or a map\n",
           id.data());
    return {};
  }

  const std::filesystem::path root =
      own_root.empty() ? root_for(*kind) : own_root;
  const std::filesystem::path target =
      root / (replaces ? existing.filename() : std::filesystem::path(id));
  const std::filesystem::path previous = replaces ? existing : target;
  ui_scripting::forget_unsafe_lua_answer(target);
  std::filesystem::path backup = previous;
  backup += ".deleting";

  std::error_code ec;
  std::filesystem::remove_all(backup, ec);
  std::filesystem::rename(previous, backup, ec);
  const bool backed_up = !ec;
  if (!backed_up && std::filesystem::exists(previous, ec)) {
    printf("[ Workshop ] Could not replace %s: files are in use\n", id.data());
    return {};
  }

  std::filesystem::create_directories(root, ec);
  ec.clear();
  std::filesystem::rename(download, target, ec);
  if (ec) {
    ec.clear();
    std::filesystem::copy(download, target,
                          std::filesystem::copy_options::recursive, ec);
    if (ec) {
      printf("[ Workshop ] Could not install %s: %s\n", id.data(),
             ec.message().c_str());
      std::error_code restore_ec;
      std::filesystem::remove_all(target, restore_ec);
      if (backed_up)
        std::filesystem::rename(backup, previous, restore_ec);
      invalidate_cache();
      return {};
    }
    std::filesystem::remove_all(download, ec);
  }
  if (backed_up)
    std::filesystem::remove_all(backup, ec);

  const std::filesystem::file_time_type::clock::time_point now =
      std::filesystem::file_time_type::clock::now();
  std::filesystem::last_write_time(target, now, ec);
  invalidate_cache();
  return target;
}

bool delete_installed(const std::string_view &id, std::string &error) {
  if (is_any_download_active() &&
      (queue::current_id().empty() || queue::current_id() == id)) {
    error = "Wait for the current download to finish.";
    return false;
  }

  invalidate_cache();
  bool found = false;
  for (const installed_item &item : find_items()) {
    if (item.id != id && item.folder != id)
      continue;
    found = true;
    if (is_loaded_by_game(item)) {
      error = "Unload the mod/map before deleting it.";
      return false;
    }

    std::error_code ec;
    std::filesystem::path trash = std::filesystem::path(item.path);
    trash += ".deleting";
    std::filesystem::remove_all(trash, ec);
    std::filesystem::rename(item.path, trash, ec);
    if (ec) {
      error = "Files are in use. Restart the game and try again.";
      return false;
    }
    std::filesystem::remove_all(trash, ec);
  }

  if (!found) {
    error = "Item is not installed.";
    return false;
  }
  scheduler::once(reload_now, scheduler::pipeline::main);
  return true;
}

void request_content_reload(const std::string_view &finished_title) {
  invalidate_cache();
  scheduler::once(
      [finished_title = std::string(finished_title)] {
        if (!is_in_match()) {
          reload_now();
          return;
        }
        std::lock_guard lock(reload_mutex);
        finished_in_match.push_back(std::string(finished_title));
      },
      scheduler::pipeline::main);
}

class installed final : public client_component {
  DEFINE_COMPONENT_NAME("workshop_installed");

public:
  void post_unpack() override {
    scheduler::loop(
        [] {
          if (is_in_match())
            return;
          std::vector<std::string> titles;
          {
            std::lock_guard lock(reload_mutex);
            titles.swap(finished_in_match);
          }
          if (titles.empty())
            return;
          reload_now();
          toast::success("Workshop",
                         titles.size() == 1
                             ? titles[0] + " is now available."
                             : std::to_string(titles.size()) +
                                   " downloaded items are now available.");
        },
        scheduler::pipeline::main, 2s);
  }
};
} // namespace workshop

REGISTER_COMPONENT(workshop::installed)
