#include <std_include.hpp>

#include "steamcmd.hpp"
#include "workshop.hpp"
#include <loader/component_loader.hpp>

#include <component/downloads_ui.hpp>
#include <component/scheduler.hpp>
#include <component/toast.hpp>

#include <server_browser/server_view.hpp>
#include <utils/nt.hpp>
#include <utils/string.hpp>

#include <deque>
#include <future>

namespace workshop {
namespace {
constexpr std::chrono::hours MAX_UNFINISHED_AGE{24 * 14};
// Two seconds of downloading before the time left is shown
constexpr int32_t MIN_SPEED_SAMPLES = 4;

std::atomic<bool> cancel_requested{false};

bool cancelled(const download_job &job) {
  return job.cancel && job.cancel->load();
}

download_result
download_with_steamcmd(const download_job &job,
                       const std::filesystem::path &destination) {
  const std::filesystem::path dir = game::get_game_path() / "steamcmd";
  const bool wine = utils::nt::is_wine();
  const auto report = [&](download_status status) {
    if (job.report)
      job.report(status);
  };

  std::string error;
  if (!steamcmd::ensure_installed(
          dir, wine,
          [&](const std::string_view &status) {
            report({std::string(status)});
          },
          error)) {
    printf("[ Workshop ] %s\n", error.c_str());
    return download_result::setup_failed;
  }

  const auto find_content = [&]() -> std::filesystem::path {
    std::error_code ec;
    for (const std::filesystem::path &root :
         steamcmd::workshop_roots(dir, wine)) {
      const std::filesystem::path folder =
          root / "content" / game::APP_ID_STR / job.id;
      if (std::filesystem::exists(folder, ec))
        return folder;
    }
    return {};
  };

  steamcmd::clear_downloads(dir);
  const int32_t max_tries = get_workshop_retry_attempts();
  int32_t fast_fails = 0;
  for (int tries = 1; find_content().empty(); ++tries) {
    if (cancelled(job))
      return download_result::cancelled;
    if (tries > max_tries)
      return download_result::failed;
    if (fast_fails >= 5) {
      std::error_code ec;
      for (const char *name : {"steamapps", "dumps", "logs", "depotcache",
                               "appcache", "userdata", "Steam"}) {
        std::filesystem::remove_all(dir / name, ec);
      }
      fast_fails = 0;
    }

    steamcmd::process steamcmd(dir, wine);
    if (!steamcmd.start("+login anonymous +workshop_download_item " +
                        std::string(game::APP_ID_STR) + " " + job.id +
                        " +quit")) {
      ++fast_fails;
      std::this_thread::sleep_for(2s);
      continue;
    }

    const std::chrono::steady_clock::time_point started =
        std::chrono::steady_clock::now();
    steamcmd::progress tracker(dir);
    while (!steamcmd.wait(1s)) {
      if (cancelled(job) || (job.pause && job.pause->load())) {
        steamcmd.terminate();
        while (!cancelled(job) && job.pause && job.pause->load())
          std::this_thread::sleep_for(300ms);
        --tries;
        break;
      }
      tracker.update(steamcmd);
      download_status status{tracker.committing()
                                 ? "Finishing download..."
                                 : "Downloading (SteamCMD)..."};
      if (tracker.started()) {
        status.downloaded = tracker.installed_bytes();
        status.total = tracker.install_total();
        status.speed = tracker.speed();
        status.eta = tracker.eta_seconds();
      }
      report(status);
    }

    if (steamcmd.missing_libraries())
      return download_result::missing_libraries;
    if (std::chrono::steady_clock::now() - started < 15s &&
        find_content().empty())
      ++fast_fails;
  }

  std::error_code ec;
  std::filesystem::rename(find_content(), destination, ec);
  steamcmd::clear_downloads(dir);
  return ec ? download_result::install_failed : download_result::success;
}

std::filesystem::path downloads_folder() {
  return game::get_game_path() / "workshop_downloads";
}

// Leaves out the parts of a file that haven't been downloaded yet
uint64_t size_on_disk(const std::filesystem::path &folder) {
  uint64_t total = 0;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(folder, ec), end;
       !ec && it != end; it.increment(ec)) {
    ULARGE_INTEGER size{};
    SetLastError(NO_ERROR);
    size.LowPart = GetCompressedFileSizeW(it->path().c_str(), &size.HighPart);
    if (size.LowPart != INVALID_FILE_SIZE || GetLastError() == NO_ERROR)
      total += size.QuadPart;
  }
  return total;
}

// Program files can do anything on the player's PC, so they decide. Waits for
// their answer, or for the download to be cancelled.
bool ask_about_program_files(const std::string &title,
                             const std::vector<std::string> &files) {
  std::string names;
  for (size_t i = 0; i < std::min<size_t>(files.size(), 4); ++i) {
    names += (i ? ", " : "") + server_browser::clean_text(files[i], 48);
  }
  if (files.size() > 4) {
    names += std::format(" and {} more", files.size() - 4);
  }

  const auto answer = std::make_shared<std::promise<bool>>();
  std::future<bool> future = answer->get_future();
  const std::uint32_t question = downloads_ui::show_confirmation(
      "Install program files?",
      std::format("The workshop item \"{}\" comes with program files: {}\n\n"
                  "These can do anything on your PC, so only continue if you "
                  "trust whoever made it.",
                  downloads_ui::shown_name(title), names),
      [answer] { answer->set_value(true); },
      [answer] { answer->set_value(false); }, true);
  while (future.wait_for(100ms) != std::future_status::ready) {
    if (cancel_requested) {
      // Don't leave it on the screen after a cancel
      downloads_ui::answer(question, false);
    }
  }
  return future.get();
}

download_result run_download(const std::string_view &id, game::ZoneType type,
                             const bool show_overlay) {
  if (launcher_downloading.load()) {
    scheduler::once(
        [] {
          toast::warn("Workshop", "Wait for the launcher download to finish.");
        },
        scheduler::pipeline::main);
    return download_result::failed;
  }

  downloading_workshop_item = true;
  cancel_requested = false;
  const workshop_info info = get_steam_workshop_info(id);
  const std::string title =
      info.title.empty() ? std::format("Workshop item {}", id) : info.title;

  download_job job{std::string(id), type, &cancel_requested, nullptr, {}};
  job.report = [&](const download_status &status) {
    downloads_ui::download_state state;
    state.active = true;
    state.hidden = !show_overlay;
    state.item_name = title;
    state.on_cancel = [] { cancel_requested = true; };
    state.downloaded_bytes = status.downloaded;
    state.total_bytes = status.total;
    state.speed_bps = static_cast<float>(status.speed);
    state.eta_seconds = static_cast<int>(status.eta);
    state.status_line = status.message;
    if (status.total) {
      state.status_line =
          human_readable_size(status.downloaded) + " / " +
          human_readable_size(status.total) +
          (status.message.empty() ? "" : " | " + status.message);
    }
    downloads_ui::update(state);
  };
  job.report({"Connecting to Steam..."});
  job.accept = [&title](const std::filesystem::path &folder) {
    const std::vector<std::string> files = find_program_files(folder);
    return files.empty() || ask_about_program_files(title, files);
  };

  const download_result result = download_item(job);
  downloads_ui::clear();
  downloading_workshop_item = false;

  if (result == download_result::success) {
    request_content_reload(title);
    scheduler::once(
        [title] { toast::success("Download finished", title + " is ready."); },
        scheduler::pipeline::main);
  } else {
    scheduler::once(
        [result] {
          if (result == download_result::cancelled)
            toast::info("Workshop", describe(result));
          else
            toast::error("Workshop", describe(result));
        },
        scheduler::pipeline::main);
  }
  return result;
}
} // namespace

const char *describe(const download_result result) {
  switch (result) {
  case download_result::success:
    return "Download complete.";
  case download_result::cancelled:
    return "Download cancelled.";
  case download_result::no_space:
    return "Not enough disk space for this download.";
  case download_result::setup_failed:
    return "SteamCMD could not be set up. Check your internet connection.";
  case download_result::install_failed:
    return "The download could not be moved into the game folder.";
  case download_result::missing_libraries:
    return "SteamCMD needs 32-bit libraries on Linux. Install lib32gcc-s1 "
           "(Debian/Ubuntu), glibc.i686 and libgcc.i686 (Fedora) or "
           "lib32-gcc-libs (Arch), then try again.";
  default:
    return "The workshop item could not be downloaded.";
  }
}

void remove_old_downloads() {
  const std::filesystem::path downloads = downloads_folder();
  const auto oldest =
      std::filesystem::file_time_type::clock::now() - MAX_UNFINISHED_AGE;
  std::vector<std::filesystem::path> old;
  std::error_code ec;
  for (const std::filesystem::directory_entry &entry :
       std::filesystem::directory_iterator(downloads, ec)) {
    std::error_code entry_ec;
    if (entry.last_write_time(entry_ec) < oldest && !entry_ec)
      old.push_back(entry.path());
  }
  for (const std::filesystem::path &path : old)
    std::filesystem::remove_all(path, ec);
}

download_result download_item(const download_job &job,
                              std::filesystem::path *installed) {
  const std::filesystem::path game_path = game::get_game_path();
  const workshop_info info = get_steam_workshop_info(job.id);

  // What's in here stays when the download stops, so it can continue later
  const std::filesystem::path downloads = downloads_folder();
  const std::filesystem::path staging = downloads / job.id;
  const std::filesystem::path steamcmd_staging = downloads / (job.id + "_cmd");
  remove_old_downloads();

  ULARGE_INTEGER free_bytes{};
  if (info.file_size &&
      GetDiskFreeSpaceExW(game_path.c_str(), &free_bytes, nullptr, nullptr) &&
      free_bytes.QuadPart + size_on_disk(staging) <
          info.file_size + (512ull << 20)) {
    return download_result::no_space;
  }

  std::error_code ec;
  std::filesystem::create_directories(staging, ec);
  // Starts its age over, see remove_old_downloads
  std::filesystem::last_write_time(
      staging, std::filesystem::file_time_type::clock::now(), ec);

  cdn_progress progress;
  std::atomic<bool> done{false};
  std::thread reporter([&] {
    double speed = 0.0;
    uint64_t last = 0;
    int32_t samples = 0;
    while (!done) {
      std::this_thread::sleep_for(500ms);
      const uint64_t received = progress.received;
      const double current = static_cast<double>(received - last) * 2.0;
      if (received && !samples) {
        // It starts partway through this one, so it doesn't count
        samples = 1;
      } else if (received) {
        // Averaging in the zero from before the start would take a while to
        // catch up
        speed = samples == 1 ? current : 0.3 * current + 0.7 * speed;
        ++samples;
      }
      last = received;

      download_status status{};
      status.total = progress.total ? progress.total.load() : info.file_size;
      status.downloaded = std::min<uint64_t>(progress.written, status.total);
      status.speed = speed;
      if (job.pause && job.pause->load()) {
        status.message = "Paused";
      } else if (!status.downloaded) {
        status.message = "Preparing download...";
      } else if (progress.retrying) {
        status.message = "Retrying...";
      }
      if (samples >= MIN_SPEED_SAMPLES && speed > 1024.0 &&
          status.total > status.downloaded) {
        status.eta = static_cast<int64_t>(
            static_cast<double>(status.total - status.downloaded) / speed);
      }
      if (job.report && !done)
        job.report(status);
    }
  });

  download_result result = download_from_steam(job.id, staging, job, progress)
                               ? download_result::success
                               : download_result::failed;
  done = true;
  reporter.join();

  std::filesystem::path finished = staging;
  if (result != download_result::success && !cancelled(job)) {
    printf("[ Workshop ] Falling back to SteamCMD for %s\n", job.id.c_str());
    std::filesystem::remove_all(steamcmd_staging, ec);
    std::filesystem::create_directories(downloads, ec);
    result = download_with_steamcmd(job, steamcmd_staging);
    finished = steamcmd_staging;
  }

  if (cancelled(job))
    result = download_result::cancelled;

  if (result == download_result::success && job.accept && !job.accept(finished))
    result = download_result::cancelled;

  if (result == download_result::success) {
    if (job.report)
      job.report({"Installing..."});
    const std::filesystem::path target =
        install_folder(finished, job.id, job.type, job.destination);
    if (target.empty())
      result = download_result::install_failed;
    else if (installed)
      *installed = target;
  }

  std::filesystem::remove_all(steamcmd_staging, ec);
  if (result == download_result::success)
    std::filesystem::remove_all(staging, ec);
  return result;
}

void start_download(const std::string_view &id, game::ZoneType type) {
  queue::add(id, type);
}

bool cancel_download() {
  if (!downloading_workshop_item.load())
    return false;
  cancel_requested = true;
  return true;
}

namespace queue {
namespace {
constexpr size_t MAX_HISTORY = 20;
// Scripts can add to the queue, and every item takes up disk space
constexpr size_t MAX_PENDING = 64;

std::mutex mutex;
std::condition_variable cv;
std::deque<entry> pending;
std::optional<entry> current;
std::deque<entry> history;
std::atomic<uint32_t> generation_counter{1};

auto by_id(const std::string_view &id) {
  return [&id](const entry &e) { return e.id == id; };
}

void worker() {
  while (true) {
    entry next{};
    {
      std::unique_lock lock(mutex);
      if (!cv.wait_for(lock, 1s, [] {
            return !pending.empty() && !is_any_download_active();
          }))
        continue;
      next = pending.front();
      pending.pop_front();
      next.state = item_state::downloading;
      current = next;
      ++generation_counter;
    }

    const download_result result =
        run_download(next.id, next.type, next.show_overlay);

    std::lock_guard lock(mutex);
    next.state = result == download_result::success     ? item_state::done
                 : result == download_result::cancelled ? item_state::cancelled
                                                        : item_state::failed;
    std::erase_if(history, by_id(next.id));
    history.push_front(next);
    if (history.size() > MAX_HISTORY)
      history.pop_back();
    current.reset();
    ++generation_counter;
  }
}
} // namespace

const char *state_name(const item_state state) {
  switch (state) {
  case item_state::queued:
    return "queued";
  case item_state::downloading:
    return "downloading";
  case item_state::done:
    return "done";
  case item_state::failed:
    return "failed";
  default:
    return "cancelled";
  }
}

bool add(const std::string_view &id, game::ZoneType type,
         const std::string_view &title, const uint64_t file_size,
         const bool show_overlay) {
  if (id.empty() || !utils::string::is_numeric(id))
    return false;

  static std::once_flag started;
  std::call_once(started, [] { std::thread(worker).detach(); });

  {
    std::lock_guard lock(mutex);
    if ((current && current->id == id) || pending.size() >= MAX_PENDING ||
        std::ranges::any_of(pending, by_id(id)))
      return false;
    pending.push_back({std::string(id), type,
                       title.empty() ? std::string(id) : std::string(title),
                       file_size, item_state::queued, -1, show_overlay});
    std::erase_if(history, by_id(id));
    ++generation_counter;
  }
  cv.notify_all();
  return true;
}

bool remove(const std::string_view &id) {
  std::lock_guard lock(mutex);
  if (!std::erase_if(pending, by_id(id)))
    return false;
  ++generation_counter;
  return true;
}

bool move(const std::string_view &id, const int32_t delta) {
  std::lock_guard lock(mutex);
  const std::ranges::borrowed_iterator_t<decltype(pending) &> it =
      std::ranges::find_if(pending, by_id(id));
  if (it == pending.end())
    return false;
  const int32_t from = static_cast<int>(it - pending.begin());
  const int32_t to =
      std::clamp(from + delta, 0, static_cast<int>(pending.size()) - 1);
  if (from == to)
    return false;
  std::remove_reference_t<entry &> item = std::move(*it);
  pending.erase(it);
  pending.insert(pending.begin() + to, std::move(item));
  ++generation_counter;
  return true;
}

void clear() {
  std::lock_guard lock(mutex);
  pending.clear();
  history.clear();
  ++generation_counter;
}

std::vector<entry> list() {
  std::lock_guard lock(mutex);
  std::vector<entry> out;
  if (current) {
    out.push_back(*current);
    out.back().position = 0;
  }
  int32_t position = 0;
  for (const entry &e : pending) {
    out.push_back(e);
    out.back().position = ++position;
  }
  for (const entry &e : history) {
    out.push_back(e);
  }
  return out;
}

int position(const std::string_view &id) {
  std::lock_guard lock(mutex);
  if (current && current->id == id)
    return 0;
  const std::ranges::borrowed_iterator_t<decltype(pending) &> it =
      std::ranges::find_if(pending, by_id(id));
  return it == pending.end() ? -1 : static_cast<int>(it - pending.begin()) + 1;
}

std::string current_id() {
  std::lock_guard lock(mutex);
  return current ? current->id : std::string{};
}

uint32_t generation() { return generation_counter; }

void notify_changed() { ++generation_counter; }
} // namespace queue
} // namespace workshop
