#pragma once

#include <functional>
#include <string>

class html_frame;

// Jobs that go through many files, which would freeze the launcher's window if
// they ran on its thread. The page starts one by name, gets an id back and asks
// for the result with `getTaskResult`.
namespace launcher::tasks {
enum class access {
  read,
  // Runs one at a time, and the game doesn't start before it is done
  write,
};

void register_task(html_frame *frame, const std::string &name, access mode,
                   std::function<std::string(const std::string &)> work);
void register_callbacks(html_frame *frame);

void wait_for_writes();
} // namespace launcher::tasks
