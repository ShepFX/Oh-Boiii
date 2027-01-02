#include <std_include.hpp>

#include "join_content.hpp"
#include "workshop.hpp"

#include <component/downloads_ui.hpp>
#include <component/scheduler.hpp>

#include <fastdl/content.hpp>
#include <game/impl/ugc/ugc.hpp>
#include <utils/string.hpp>

#include <stop_token>

namespace workshop {
namespace {
struct join_download {
  std::string title;
  std::vector<fastdl::server_item> items;
  std::function<void(join_content)> done;
  bool started_in_match{};
  std::stop_source stop;
  // Another join took its place, so nobody waits for this one
  std::atomic<bool> replaced{false};
};
using join_download_ptr = std::shared_ptr<join_download>;

std::mutex current_mutex;
join_download_ptr current;
// One at a time. The next one waits until the last one has stopped.
std::mutex download_mutex;

bool is_in_match() {
  return game::com::Com_IsInGame() && !game::com::Com_IsRunningUILevel();
}

std::string describe_item(const fastdl::server_item &item) {
  return std::format(
      "{} '{}'", item.type == game::ZoneType::MOD ? "mod" : "map", item.name);
}

void show_message(const std::string &message) {
  printf("[ Workshop ] %s\n", message.c_str());
  game::ui::UI_OpenErrorPopupWithMessage(game::LOCAL_CLIENT_0,
                                         game::errorCode::UI, message.c_str());
}

std::string find_workshop_id(const fastdl::server_item &item) {
  for (const std::string &id : {item.name, item.workshop_id}) {
    if (!id.empty() && utils::string::is_numeric(id)) {
      return id;
    }
  }
  return {};
}

download_result download(const join_download_ptr &job,
                         const fastdl::server_item &item) {
  const std::stop_token stop = job->stop.get_token();
  std::atomic<bool> cancel{false};
  const std::stop_callback on_stop(stop, [&cancel] { cancel = true; });

  download_job request{find_workshop_id(item), item.type, &cancel, nullptr, {}};
  request.destination = server_downloads_folder(item.type);
  request.accept = [&](const std::filesystem::path &folder) {
    const std::vector<std::string> libraries = find_program_files(folder);
    return libraries.empty() ||
           fastdl::ask_about_libraries(libraries, job->title, stop);
  };
  request.report = [&job](const download_status &status) {
    if (job->stop.stop_requested()) {
      return;
    }
    downloads_ui::download_state state;
    state.active = true;
    state.joining = true;
    state.item_name = job->title;
    state.downloaded_bytes = status.downloaded;
    state.total_bytes = status.total;
    state.speed_bps = static_cast<float>(status.speed);
    state.eta_seconds = static_cast<int>(status.eta);
    state.status_line = status.message.empty()
                            ? "Downloading from the Steam Workshop..."
                            : status.message;
    state.on_cancel = [job] {
      job->stop.request_stop();
      // Stopping can take a moment
      downloads_ui::clear();
    };
    downloads_ui::update(state);
  };
  request.report({"Connecting to Steam..."});
  return download_item(request);
}

void finish(const join_download_ptr &job, const download_result result,
            const fastdl::server_item &failed) {
  {
    const std::lock_guard lock(current_mutex);
    if (current == job) {
      current = nullptr;
    }
  }
  if (job->replaced) {
    return;
  }
  if (result == download_result::cancelled) {
    printf("[ Workshop ] Download stopped. Join again to continue where it "
           "stopped.\n");
    job->done(join_content::stopped);
    return;
  }
  if (result != download_result::success) {
    show_message(std::format("Could not download the {}.\n\n{}",
                             describe_item(failed), describe(result)));
    job->done(join_content::stopped);
    return;
  }
  if (is_in_match() && !job->started_in_match) {
    // They found something else to play in the meantime
    request_content_reload(job->title);
    job->done(join_content::stopped);
    return;
  }

  game::ugc::UGC_LoadPools_Impl();
  // Or joining again would download it again, without an end
  const auto missing = std::ranges::find_if_not(job->items, is_installed);
  if (missing != job->items.end()) {
    show_message(std::format("The Workshop item {} is not the {} used "
                             "here.\n\nAsk the host where to get it.",
                             find_workshop_id(*missing),
                             describe_item(*missing)));
    job->done(join_content::stopped);
    return;
  }
  job->done(join_content::downloaded);
}

void run(const join_download_ptr &job) {
  const std::lock_guard lock(download_mutex);
  download_result result = download_result::cancelled;
  fastdl::server_item failed;
  if (!job->stop.stop_requested()) {
    if (launcher_downloading || downloading_workshop_item.exchange(true)) {
      scheduler::once(
          [job] {
            if (!job->replaced) {
              show_message("Another Workshop download is still running. Join "
                           "again when it's done.");
              job->done(join_content::stopped);
            }
          },
          scheduler::pipeline::main);
      return;
    }
    for (const fastdl::server_item &item : job->items) {
      failed = item;
      result = download(job, item);
      if (result != download_result::success) {
        break;
      }
    }
    if (!job->stop.stop_requested()) {
      // Stopping it cleared the panel, and another join may use it by now
      downloads_ui::clear();
    }
    downloading_workshop_item = false;
  }
  scheduler::once([job, result, failed] { finish(job, result, failed); },
                  scheduler::pipeline::main);
}
} // namespace

std::vector<std::string>
find_program_files(const std::filesystem::path &folder) {
  std::vector<std::string> libraries;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(folder, ec), end;
       !ec && it != end; it.increment(ec)) {
    const std::string name = it->path().filename().string();
    if (fastdl::is_library(name) || fastdl::has_program_code(it->path())) {
      libraries.push_back(name);
    }
  }
  return libraries;
}

bool is_installed(const fastdl::server_item &item) {
  return item.type == game::ZoneType::MOD ? has_mod(item.name)
                                          : has_usermap(item.name);
}

void stop_join_download() {
  const std::lock_guard lock(current_mutex);
  if (current) {
    current->replaced = true;
    current->stop.request_stop();
    current = nullptr;
    downloads_ui::clear();
  }
}

void get_missing_content(const std::string &title,
                         std::vector<fastdl::server_item> items,
                         std::function<void(join_content)> done) {
  stop_join_download();
  std::erase_if(items, is_installed);
  if (items.empty()) {
    done(join_content::ready);
    return;
  }
  for (const fastdl::server_item &item : items) {
    if (find_workshop_id(item).empty()) {
      show_message(std::format(
          "You don't have the {}.\n\nIt can't be downloaded from the server, "
          "which doesn't say what Workshop item it is either. Ask the host "
          "where to get it.",
          describe_item(item)));
      done(join_content::stopped);
      return;
    }
  }
  if (!fastdl::downloads_enabled()) {
    show_message(std::format(
        "You don't have the {}.\n\nDownloads are turned off (cl_wwwDownload "
        "0). You can get it from the Workshop page in the launcher, where its "
        "ID is {}.",
        describe_item(items[0]), find_workshop_id(items[0])));
    done(join_content::stopped);
    return;
  }

  const auto job = std::make_shared<join_download>();
  job->title = title;
  job->items = std::move(items);
  job->done = std::move(done);
  job->started_in_match = is_in_match();
  {
    const std::lock_guard lock(current_mutex);
    current = job;
  }
  std::thread(run, job).detach();
}
} // namespace workshop
