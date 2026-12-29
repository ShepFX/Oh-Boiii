#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include "command.hpp"
#include "downloads_ui.hpp"
#include "fastdl.hpp"
#include "lua/ui_scripting.hpp"
#include "party.hpp"
#include "path.hpp"
#include "scheduler.hpp"
#include "toast.hpp"
#include "workshop/workshop.hpp"

#include <fastdl/downloader.hpp>
#include <game/impl/ugc/ugc.hpp>
#include <game/utils.hpp>
#include <utils/string.hpp>

#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <future>
#include <thread>

namespace fastdl {
namespace {
constexpr std::chrono::milliseconds UI_INTERVAL{100};
// Checking files that are already right is quick, so it isn't worth a flash of
// the progress panel. Downloading always is.
constexpr std::chrono::milliseconds UI_DELAY{700};
constexpr std::chrono::seconds UNLOAD_TIMEOUT{60};
// Loading screens can pass through the menus
constexpr std::chrono::seconds LEFT_SERVER_DELAY{5};
constexpr size_t MAX_SHOWN_NAME_LENGTH = 48;

game::EngineDependentDvarMut cl_wwwDownload;

struct sync_job {
  server_content content;
  download_request request;
  std::function<void(sync_result)> done;
  bool started_in_match{};
  std::stop_source stop;
  // Another connect took its place, so it ends without a word
  std::atomic_bool replaced{};
};
using job_ptr = std::shared_ptr<sync_job>;

std::mutex jobs_mutex;
std::condition_variable_any job_added;
job_ptr next_job;
job_ptr current_job;
std::jthread worker;

std::filesystem::path staging_folder() {
  return game::get_game_path() / "fastdl_downloads";
}

bool is_in_match() {
  return game::com::Com_IsInGame() && !game::com::Com_IsRunningUILevel();
}

hash_cache &hashes() {
  static hash_cache cache(game::get_game_path() / "boiii_players" / "user" /
                          "fastdl_hashes.json");
  return cache;
}

bool same_folder(const std::filesystem::path &a,
                 const std::filesystem::path &b) {
  std::error_code ec;
  return std::filesystem::equivalent(a, b, ec) && !ec;
}

// Waits for an answer from another thread without holding up a cancel
template <typename T>
std::optional<T> wait_for(std::future<T> &answer, const std::stop_token &stop,
                          const std::chrono::steady_clock::duration timeout =
                              std::chrono::hours(24)) {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  while (answer.wait_for(100ms) != std::future_status::ready) {
    if (stop.stop_requested() || std::chrono::steady_clock::now() > deadline) {
      return std::nullopt;
    }
  }
  return answer.get();
}

class progress_reporter {
public:
  explicit progress_reporter(const job_ptr &job) : job_(job) {}
  ~progress_reporter() { downloads_ui::clear(); }

  progress_reporter(progress_reporter &&) = delete;
  progress_reporter(const progress_reporter &) = delete;
  progress_reporter &operator=(progress_reporter &&) = delete;
  progress_reporter &operator=(const progress_reporter &) = delete;

  void operator()(const download_progress &progress) {
    const auto now = std::chrono::steady_clock::now();
    const bool new_phase = progress.phase != this->phase_;
    if ((now - this->last_update_ < UI_INTERVAL && !new_phase) ||
        (progress.phase != download_phase::downloading &&
         now - this->started_ < UI_DELAY)) {
      return;
    }
    if (new_phase) {
      this->phase_ = progress.phase;
      this->last_bytes_ = progress.bytes_received;
      this->speed_ = 0.0;
    } else {
      const double seconds =
          std::chrono::duration<double>(now - this->last_update_).count();
      const double current =
          static_cast<double>(progress.bytes_received - this->last_bytes_) /
          seconds;
      // Settles in about two seconds however often this is called
      const double weight = 1.0 - std::exp(-seconds / 2.0);
      this->speed_ = this->speed_ == 0.0
                         ? current
                         : this->speed_ + weight * (current - this->speed_);
      this->last_bytes_ = progress.bytes_received;
    }
    this->last_update_ = now;

    downloads_ui::download_state state{};
    state.active = true;
    state.joining = true;
    state.item_name = this->job_->content.server_name;
    state.status_line = describe(progress);
    state.downloaded_bytes = progress.bytes_done;
    state.total_bytes = progress.bytes_total;
    if (progress.phase == download_phase::downloading) {
      state.speed_bps = static_cast<float>(this->speed_);
      if (this->speed_ > 1024.0) {
        state.eta_seconds = static_cast<int>(
            static_cast<double>(progress.bytes_total - progress.bytes_done) /
            this->speed_);
      }
    }
    state.on_cancel = [job = this->job_] { job->stop.request_stop(); };
    downloads_ui::update(state);
  }

private:
  job_ptr job_;
  std::chrono::steady_clock::time_point started_{
      std::chrono::steady_clock::now()};
  std::chrono::steady_clock::time_point last_update_{};
  std::optional<download_phase> phase_;
  std::uint64_t last_bytes_{};
  double speed_{};

  static std::string describe(const download_progress &progress) {
    switch (progress.phase) {
    case download_phase::connecting:
      return "Asking the server for its files...";
    case download_phase::waiting:
      return "The server is getting its files ready...";
    case download_phase::checking:
      return "Checking your files...";
    case download_phase::installing:
      return "Installing...";
    default:
      return "Downloading...";
    }
  }
};

bool is_from_folder(const game::ugc::UGCItem &item,
                    const std::filesystem::path &folder) {
  return item.publisherId[0] && item.absolutePathZoneFiles[0] &&
         same_folder(content_root(item.absolutePathZoneFiles), folder);
}

// The loaded mod keeps its files open. It's loaded again when connecting.
bool unload_content(
    const std::function<bool(const game::ugc::UGCItem &)> &should_unload,
    const std::stop_token &stop) {
  const auto unloaded = std::make_shared<std::promise<bool>>();
  std::future<bool> future = unloaded->get_future();
  scheduler::once(
      [unloaded, should_unload] {
        const bool is_mod = should_unload(*game::ugc::active_mod);
        if (is_in_match()) {
          unloaded->set_value(!is_mod &&
                              !should_unload(*game::ugc::active_usermap));
          return;
        }
        if (!is_mod) {
          unloaded->set_value(true);
          return;
        }
        workshop::setup_same_mod_as_host(game::LOCAL_CLIENT_0, {}, {}, true);
        scheduler::schedule(
            [unloaded] {
              if (workshop::are_xzones_loading()) {
                return scheduler::COND_CONTINUE;
              }
              unloaded->set_value(true);
              return scheduler::COND_END;
            },
            scheduler::pipeline::main, 100ms);
      },
      scheduler::pipeline::main);
  return wait_for(future, stop, UNLOAD_TIMEOUT).value_or(false);
}

const game::ugc::ExtendedUGCPool &pool_for(const game::ZoneType type) {
  return type == game::ZoneType::MOD ? game::ugc::modsPool
                                     : game::ugc::usermapsPool;
}

bool is_item(const game::ugc::UGCItem &entry, const server_item &item) {
  return item.name == std::string_view(entry.internalName) ||
         item.name == std::string_view(entry.publisherId);
}

// The folder the game would load this item from
std::filesystem::path active_folder(const server_item &item) {
  const game::ugc::ExtendedUGCPool &pool = pool_for(item.type);
  for (uint32_t i = 0; i < pool.count; ++i) {
    if (is_item(pool.data[i], item)) {
      return content_root(pool.data[i].absolutePathZoneFiles);
    }
  }
  return {};
}

content_item make_item(const server_item &item) {
  const std::string kind =
      item.type == game::ZoneType::MOD ? "mods" : "usermaps";
  const std::u8string folder_name(item.name.begin(), item.name.end());

  // What the player installed is used if it matches, but never changed
  content_item result{.remote_path = kind + "/" + item.name,
                      .target = workshop::server_downloads_folder(item.type) /
                                folder_name,
                      .existing = {}};
  const auto add = [&result](const std::filesystem::path &folder) {
    std::error_code ec;
    if (std::filesystem::is_directory(folder, ec) &&
        std::ranges::none_of(result.existing, [&](const auto &other) {
          return same_folder(other, folder);
        })) {
      result.existing.push_back(folder);
    }
  };

  const game::ugc::ExtendedUGCPool &pool = pool_for(item.type);
  for (uint32_t i = 0; i < pool.count; ++i) {
    if (is_item(pool.data[i], item)) {
      add(content_root(pool.data[i].absolutePathZoneFiles));
    }
  }
  add(game::get_game_path() / kind / folder_name);
  for (const std::string &id : {item.name, item.workshop_id}) {
    if (!id.empty() && utils::string::is_numeric(id)) {
      add(path::steam_workshop_content_directory() / id);
    }
  }
  add(result.target);
  return result;
}

// The mod can be loaded already, but from another copy than the server's
bool unload_other_copies(const server_content &content,
                         const download_result &result,
                         const std::stop_token &stop) {
  for (size_t i = 0; i < result.items.size(); ++i) {
    const server_item &item = content.items[i];
    if (!result.items[i].available || item.type != game::ZoneType::MOD) {
      continue;
    }
    const auto is_other_copy = [item, folder = result.items[i].folder](
                                   const game::ugc::UGCItem &loaded) {
      return &loaded == game::ugc::active_mod.get() && is_item(loaded, item) &&
             loaded.absolutePathZoneFiles[0] && !is_from_folder(loaded, folder);
    };
    if (!unload_content(is_other_copy, stop)) {
      return false;
    }
  }
  return true;
}

// The copies the last server needed go in front of the player's own. That ends
// once they've left it.
enum class visit { joining_from_match, joining, playing };
visit current_visit = visit::joining;
std::optional<std::chrono::steady_clock::time_point> in_menus_since;

void restore_own_copies() {
  if (is_in_match()) {
    if (current_visit == visit::joining) {
      current_visit = visit::playing;
    }
    in_menus_since.reset();
    return;
  }
  if (current_visit == visit::joining_from_match) {
    current_visit = visit::joining;
  }
  // A server that changes maps keeps its players connected
  if (current_visit != visit::playing || is_syncing() ||
      !game::com::Com_IsRunningUILevel() ||
      party::is_dedi_server(party::get_connected_server()) ||
      workshop::are_xzones_loading()) {
    in_menus_since.reset();
    return;
  }
  const auto now = std::chrono::steady_clock::now();
  if (!in_menus_since) {
    in_menus_since = now;
  }
  if (now - *in_menus_since < LEFT_SERVER_DELAY) {
    return;
  }
  // The game keeps reading from the loaded mod's folder, so that one stays
  // until it's unloaded
  if (workshop::drop_preferred_folders([](const auto &folder) {
        return !is_from_folder(*game::ugc::active_mod, folder);
      })) {
    game::ugc::UGC_LoadPools_Impl();
  }
}

void finish(const job_ptr &job, const download_result &result) {
  if (job->replaced) {
    return;
  }
  if (result.outcome == download_outcome::cancelled) {
    printf("[ FastDL ] Download stopped. Join again to continue where it "
           "stopped.\n");
    job->done(sync_result::stopped);
    return;
  }
  if (result.outcome == download_outcome::failed) {
    printf("[ FastDL ] Download failed: %s\n", result.error.c_str());
    const std::string message =
        "The download from the server failed.\n\n" + result.error;
    game::ui::UI_OpenErrorPopupWithMessage(
        game::LOCAL_CLIENT_0, game::errorCode::UI, message.c_str());
    job->done(sync_result::stopped);
    return;
  }

  bool changed = false;
  bool reload = false;
  for (size_t i = 0; i < result.items.size(); ++i) {
    const item_result &item = result.items[i];
    if (!item.available) {
      continue;
    }
    changed |= item.changed;
    current_visit = is_in_match() ? visit::joining_from_match : visit::joining;
    if (item.changed ||
        !same_folder(active_folder(job->content.items[i]), item.folder)) {
      workshop::prefer_folder(item.folder);
      reload = true;
    }
  }
  if (is_in_match() && !job->started_in_match) {
    // They found something else to play in the meantime
    workshop::request_content_reload(job->content.server_name);
    job->done(sync_result::stopped);
    return;
  }
  if (reload) {
    game::ugc::UGC_LoadPools_Impl();
  }
  job->done(changed ? sync_result::updated : sync_result::unchanged);
}

void run(const job_ptr &job) {
  const std::stop_token stop = job->stop.get_token();
  download_result result;
  {
    const auto reporter = std::make_shared<progress_reporter>(job);
    download_request &request = job->request;
    request.hashes = &hashes();
    request.report = [reporter](const download_progress &progress) {
      (*reporter)(progress);
    };
    request.report_refused = [](const std::string &url) {
      printf("[ FastDL ] Blocked %s, because it leads into a private network "
             "the server isn't in\n",
             url.c_str());
    };
    request.allow_libraries = [&](const std::vector<std::string> &libraries) {
      return ask_about_libraries(libraries, job->content.server_name, stop);
    };
    request.release_folder = [&](const std::filesystem::path &folder) {
      ui_scripting::forget_unsafe_lua_answer(folder);
      return unload_content(
          [folder](const game::ugc::UGCItem &loaded) {
            return is_from_folder(loaded, folder);
          },
          stop);
    };
    result = download_content(request, stop);
    if (result.outcome == download_outcome::ready &&
        !unload_other_copies(job->content, result, stop)) {
      result.outcome = stop.stop_requested() ? download_outcome::cancelled
                                             : download_outcome::failed;
      result.error = "The server uses another version of the loaded mod. Leave "
                     "the match, then join again.";
    }
    request.report = {};
  }
  scheduler::once([job, result] { finish(job, result); },
                  scheduler::pipeline::main);
}

void work(const std::stop_token &stop) {
  while (true) {
    job_ptr job;
    {
      std::unique_lock lock(jobs_mutex);
      if (!job_added.wait(lock, stop, [] { return next_job != nullptr; })) {
        return;
      }
      job = std::exchange(next_job, nullptr);
      current_job = job;
    }
    run(job);
    const std::lock_guard lock(jobs_mutex);
    current_job = nullptr;
  }
}

void replace(const job_ptr &job) {
  if (job) {
    job->replaced = true;
    job->stop.request_stop();
  }
}
} // namespace

bool ask_about_libraries(const std::vector<std::string> &libraries,
                         const std::string &server,
                         const std::stop_token &stop) {
  std::string names;
  for (size_t i = 0; i < std::min<size_t>(libraries.size(), 4); ++i) {
    std::string name = libraries[i].substr(libraries[i].find_last_of('/') + 1);
    if (name.size() > MAX_SHOWN_NAME_LENGTH) {
      // The end says what kind of file it is
      name = "..." + name.substr(name.size() - MAX_SHOWN_NAME_LENGTH);
    }
    names += (i ? ", " : "") + name;
  }
  if (libraries.size() > 4) {
    names += std::format(" and {} more", libraries.size() - 4);
  }

  const auto answer = std::make_shared<std::promise<bool>>();
  std::future<bool> future = answer->get_future();
  const std::uint32_t question = downloads_ui::show_confirmation(
      "Download program files?",
      std::format("The server \"{}\" uses a mod with program files: {}\n\n"
                  "These can do anything on your PC, so only continue if you "
                  "trust this server.",
                  server, names),
      [answer] { answer->set_value(true); },
      [answer] { answer->set_value(false); }, true);
  const std::optional<bool> allowed = wait_for(future, stop);
  if (!allowed) {
    // Don't leave it on the screen after a cancel
    downloads_ui::answer(question, false);
  }
  return allowed.value_or(false);
}

void sync(server_content content, std::function<void(sync_result)> done) {
  std::erase_if(content.items, [](const server_item &item) {
    return !is_safe_name(item.name) || item.name.contains('/');
  });
  std::erase_if(content.base_urls, [](const std::string &url) {
    return !url.starts_with("http://") && !url.starts_with("https://");
  });
  for (std::string &url : content.base_urls) {
    while (url.ends_with('/')) {
      url.pop_back();
    }
  }

  job_ptr job;
  if (!content.items.empty() && !content.base_urls.empty() &&
      downloads_enabled()) {
    job = std::make_shared<sync_job>();
    job->request.base_urls = content.base_urls;
    job->request.server = content.address;
    job->request.staging = staging_folder();
    for (const server_item &item : content.items) {
      job->request.items.push_back(make_item(item));
    }
    job->content = std::move(content);
    job->done = done;
    job->started_in_match = is_in_match();
  }

  {
    const std::lock_guard lock(jobs_mutex);
    replace(current_job);
    replace(next_job);
    next_job = job;
    if (job && !worker.joinable()) {
      worker = std::jthread(work);
    }
  }
  if (job) {
    job_added.notify_one();
  } else {
    done(sync_result::unchanged);
  }
}

bool downloads_enabled() { return cl_wwwDownload.get_bool(); }

bool is_syncing() {
  const std::lock_guard lock(jobs_mutex);
  return current_job != nullptr || next_job != nullptr;
}

class component final : public client_component {
  DEFINE_COMPONENT_NAME("fastdl");

public:
  void post_unpack() override {
    cl_wwwDownload = game::register_dvar_bool(
        "cl_wwwDownload", true, game::dvarFlags_e::ARCHIVE,
        "Download missing and outdated maps and mods from the server");
    command::add("fastdl_cancel", [] { downloads_ui::cancel(); });
    // A download cleans up too, but there may not be another one
    scheduler::once([] { remove_old_parts(staging_folder()); },
                    scheduler::pipeline::slow);
    scheduler::loop(restore_own_copies, scheduler::pipeline::main, 1s);
  }

  void pre_destroy() override {
    {
      const std::lock_guard lock(jobs_mutex);
      replace(current_job);
      replace(next_job);
      next_job = nullptr;
    }
    if (worker.joinable()) {
      worker.request_stop();
      worker.join();
    }
  }
};
} // namespace fastdl

REGISTER_COMPONENT(fastdl::component)
