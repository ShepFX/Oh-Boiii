#include <std_include.hpp>

#include "html/html_frame.hpp"
#include "launcher_tasks.hpp"
#include "launcher_workshop.hpp"

#include <condition_variable>
#include <mutex>
#include <thread>

namespace launcher::tasks {
namespace {
std::mutex mutex;
std::condition_variable writes_done;
size_t running_writes = 0;
uint64_t last_id = 0;
std::unordered_map<std::string, std::string> results;

std::mutex write_mutex;

std::string
run_work(const std::function<std::string(const std::string &)> &work,
         const std::string &argument) {
  try {
    return work(argument);
  } catch (const std::exception &e) {
    printf("Launcher task failed: %s\n", e.what());
    return "error";
  }
}
} // namespace

void register_task(html_frame *frame, const std::string &name,
                   const access mode,
                   std::function<std::string(const std::string &)> work) {
  frame->register_callback(
      name,
      [mode, work = std::move(work)](
          const std::vector<html_argument> &params) -> CComVariant {
        const std::string argument = !params.empty() && params[0].is_string()
                                         ? params[0].get_string()
                                         : "";
        std::string id;
        {
          std::lock_guard lock(mutex);
          id = std::to_string(++last_id);
          if (mode == access::write) {
            ++running_writes;
          }
        }

        std::thread([mode, work, argument, id] {
          std::string result;
          if (mode == access::write) {
            std::lock_guard lock(write_mutex);
            result = run_work(work, argument);
          } else {
            result = run_work(work, argument);
          }

          std::lock_guard lock(mutex);
          results[id] = std::move(result);
          if (mode == access::write) {
            --running_writes;
            writes_done.notify_all();
          }
        }).detach();
        return CComVariant(id.c_str());
      });
}

void register_callbacks(html_frame *frame) {
  // Empty while the task is running
  frame->register_callback(
      "getTaskResult",
      [](const std::vector<html_argument> &params) -> CComVariant {
        if (params.empty() || !params[0].is_string()) {
          return CComVariant("");
        }

        std::lock_guard lock(mutex);
        const auto result = results.find(params[0].get_string());
        if (result == results.end()) {
          return CComVariant("");
        }
        const std::string text = "done:" + result->second;
        results.erase(result);
        return workshop::utf8_variant(text);
      });
}

void wait_for_writes() {
  std::unique_lock lock(mutex);
  writes_done.wait(lock, [] { return running_writes == 0; });
}
} // namespace launcher::tasks
