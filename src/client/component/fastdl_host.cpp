#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include "command.hpp"
#include "fastdl.hpp"
#include "network.hpp"
#include "scheduler.hpp"

#include <fastdl/content.hpp>
#include <game/utils.hpp>
#include <utils/http_file_server.hpp>
#include <utils/io.hpp>

#include <algorithm>
#include <condition_variable>
#include <set>
#include <thread>

// Shares the loaded mod and custom map with players over HTTP, on the TCP port
// with the same number as the game's UDP port
namespace fastdl {
namespace {
constexpr std::chrono::minutes RESCAN_INTERVAL{1};

game::EngineDependentDvarMut sv_wwwPort;
game::EngineDependentDvarMut sv_wwwMaxRate;

struct shared_folder {
  std::filesystem::path root;
  // Such as "usermaps/zm_map"
  std::string remote_path;

  bool operator==(const shared_folder &) const = default;
};

utils::http::file_server server;
std::atomic<uint16_t> current_port{};

std::mutex folders_mutex;
std::condition_variable_any folders_changed;
std::vector<shared_folder> folders;
bool rescan_requested{};
bool write_requested{};
std::jthread worker;

std::string to_utf8(const std::filesystem::path &path) {
  const std::u8string text = path.generic_u8string();
  return {text.begin(), text.end()};
}

struct local_file {
  std::filesystem::path path;
  content_file info;
};

std::vector<local_file> list_files(const std::filesystem::path &root,
                                   std::set<std::string> &skipped) {
  std::vector<local_file> files;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(root, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code file_ec;
    if (!it->is_regular_file(file_ec) || file_ec) {
      continue;
    }
    local_file file{
        .path = it->path(),
        .info = {.name = to_utf8(it->path().lexically_relative(root)),
                 .size = it->file_size(file_ec),
                 .sha1 = {}}};
    if (file_ec) {
      continue;
    }
    if (is_shareable(file.info.name)) {
      files.push_back(std::move(file));
    } else if (file.info.name != "manifest.json") {
      skipped.insert(file.info.name);
    }
  }
  std::ranges::sort(files, {}, [](const local_file &f) { return f.info.name; });
  return files;
}

std::string share(const shared_folder &folder, hash_cache &hashes,
                  const std::stop_token &stop, const std::string &previous) {
  std::set<std::string> skipped;
  std::vector<local_file> files = list_files(folder.root, skipped);
  if (previous.empty()) {
    uint64_t size = 0;
    for (const local_file &file : files) {
      size += file.info.size;
    }
    printf("[ FastDL ] Preparing %s (%zu files, %.1f MB)\n",
           folder.remote_path.c_str(), files.size(),
           static_cast<double>(size) / (1024.0 * 1024.0));
    for (const std::string &name : skipped) {
      printf("[ FastDL ] Not sharing %s\n", name.c_str());
    }
  }

  // Steam keeps workshop items without the "zone" folder that the game wants
  // in its own folders
  std::error_code ec;
  const std::string prefix =
      std::filesystem::is_directory(folder.root / "zone", ec) ? "" : "zone/";
  std::vector<content_file> manifest;
  for (local_file &file : files) {
    file.info.sha1 = hashes.get(file.path, stop);
    if (stop.stop_requested()) {
      return previous;
    }
    if (file.info.sha1.empty()) {
      // Being written to right now. The next scan gets it.
      printf("[ FastDL ] Can't read %s, trying again later\n",
             file.info.name.c_str());
      return previous;
    }
    file.info.name = prefix + file.info.name;
    manifest.push_back(file.info);
  }
  if (manifest.empty()) {
    return previous;
  }

  std::string json = write_manifest(manifest);
  if (json != previous) {
    for (const local_file &file : files) {
      server.publish(
          folder.remote_path + "/" + file.info.name,
          {.path = file.path, .content = {}, .size = file.info.size});
    }
    server.publish(folder.remote_path + "/manifest.json",
                   {.path = {}, .content = json, .size = json.size()});
    printf("[ FastDL ] %s is ready for players to download\n",
           folder.remote_path.c_str());
  }
  return json;
}

// For servers that put their files on a website of their own
void write_manifest_file(const shared_folder &folder, hash_cache &hashes,
                         const std::stop_token &stop) {
  std::set<std::string> skipped;
  std::vector<content_file> manifest;
  for (local_file &file : list_files(folder.root, skipped)) {
    file.info.sha1 = hashes.get(file.path, stop);
    if (file.info.sha1.empty()) {
      printf("[ FastDL ] Can't read %s\n", file.info.name.c_str());
      return;
    }
    manifest.push_back(std::move(file.info));
  }
  const std::filesystem::path target = folder.root / "manifest.json";
  if (!utils::io::write_file(target, write_manifest(manifest))) {
    printf("[ FastDL ] Can't write %s\n", target.string().c_str());
    return;
  }
  printf("[ FastDL ] Wrote %s (%zu files). Upload that folder so it's "
         "reachable at <sv_wwwBaseURL>/%s/\n",
         target.string().c_str(), manifest.size(), folder.remote_path.c_str());
}

void work(const std::stop_token &stop) {
  hash_cache hashes(game::get_game_path() / "boiii_players" / "user" /
                    "fastdl_server_hashes.json");
  // By remote path
  std::unordered_map<std::string, std::string> manifests;
  while (!stop.stop_requested()) {
    std::vector<shared_folder> current;
    bool write = false;
    {
      std::unique_lock lock(folders_mutex);
      folders_changed.wait_for(lock, stop, RESCAN_INTERVAL,
                               [] { return rescan_requested; });
      rescan_requested = false;
      write = std::exchange(write_requested, false);
      current = folders;
    }
    if (server.is_running()) {
      for (const shared_folder &folder : current) {
        std::string &manifest = manifests[folder.remote_path];
        manifest = share(folder, hashes, stop, manifest);
      }
    }
    if (write) {
      if (current.empty()) {
        printf("[ FastDL ] No mod or custom map is loaded\n");
      }
      for (const shared_folder &folder : current) {
        write_manifest_file(folder, hashes, stop);
      }
    }
    hashes.save();
  }
}

std::vector<shared_folder> find_loaded_content() {
  std::vector<shared_folder> result;
  const auto add = [&result](const std::string &kind,
                             const std::string_view name,
                             const game::ugc::UGCItem &item) {
    if (name.empty() || name == "usermaps" || !is_safe_name(name) ||
        !item.absolutePathZoneFiles[0]) {
      return;
    }
    shared_folder folder{.root = content_root(item.absolutePathZoneFiles),
                         .remote_path = kind + "/" + std::string(name)};
    std::error_code ec;
    if (std::filesystem::is_directory(folder.root, ec) &&
        !std::filesystem::equivalent(folder.root, game::get_game_path(), ec) &&
        std::ranges::find(result, folder) == result.end()) {
      result.push_back(std::move(folder));
    }
  };

  const game::ugc::UGCItem &mod = *game::ugc::active_mod;
  add("mods", mod.publisherId, mod);
  const game::ugc::UGCItem &usermap = *game::ugc::active_usermap;
  add("usermaps", usermap.internalName, usermap);
  add("usermaps", usermap.publisherId, usermap);
  return result;
}

void update_server() {
  const uint16_t wanted = !game::fastdl_enabled().value_or(false) ? uint16_t{0}
                          : sv_wwwPort.get_int() != 0
                              ? static_cast<uint16_t>(sv_wwwPort.get_int())
                              : network::get_bound_port();
  static uint16_t tried = 0;
  if (wanted != tried) {
    tried = wanted;
    current_port = 0;
    server.stop();
    if (wanted != 0) {
      if (server.start(wanted)) {
        current_port = wanted;
        printf("[ FastDL ] Players can download maps and mods from TCP port "
               "%hu. Forward it like the game's UDP port.\n",
               wanted);
      } else {
        printf("[ FastDL ] TCP port %hu is taken, so players can't download "
               "from this server. Set sv_wwwPort to a free one.\n",
               wanted);
      }
    }
  }
  server.set_bytes_per_second(static_cast<uint64_t>(sv_wwwMaxRate.get_int()) *
                              1024);
}

void update() {
  const bool was_running = hosted_port() != 0;
  update_server();

  std::vector<shared_folder> loaded = find_loaded_content();
  const std::lock_guard lock(folders_mutex);
  if (loaded == folders && was_running == (hosted_port() != 0)) {
    return;
  }
  for (const shared_folder &folder : loaded) {
    server.announce(folder.remote_path + "/manifest.json");
  }
  folders = std::move(loaded);
  rescan_requested = true;
  folders_changed.notify_one();
}

void request_scan(const bool write) {
  const std::lock_guard lock(folders_mutex);
  rescan_requested = true;
  write_requested |= write;
  folders_changed.notify_one();
}
} // namespace

uint16_t hosted_port() { return current_port; }

class host_component final : public server_component {
  DEFINE_COMPONENT_NAME("fastdl_host");

public:
  void post_unpack() override {
    sv_wwwPort = game::register_dvar_int(
        "sv_wwwPort", 0, 0, 65535, game::dvarFlags_e::NONE,
        "TCP port for downloads. 0 uses the number of the game's port");
    sv_wwwMaxRate = game::register_dvar_int(
        "sv_wwwMaxRate", 0, 0, 1024 * 1024, game::dvarFlags_e::NONE,
        "Most KB per second that downloads may use together. 0 is no limit");

    command::add("fastdl_refresh", [] { request_scan(false); });
    command::add("fastdl_manifest", [] { request_scan(true); });

    worker = std::jthread(work);
    scheduler::loop(update, scheduler::pipeline::main, 1s);
  }

  void pre_destroy() override {
    if (worker.joinable()) {
      worker.request_stop();
      worker.join();
    }
    server.stop();
  }
};
} // namespace fastdl

REGISTER_COMPONENT(fastdl::host_component)
