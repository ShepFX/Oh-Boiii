#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

// Download progress and yes/no questions. The game's own menus show them, see
// data/ui_scripts/downloads. If those aren't there to do so, such as during a
// match or with -nouiscripts, the ImGui overlay does.
namespace downloads_ui {
struct download_state {
  bool active{false};
  bool hidden{false};
  // The player is waiting for it to get into a server
  bool joining{false};
  std::string item_name;
  std::uint64_t downloaded_bytes{0};
  std::uint64_t total_bytes{0}; // 0 = unknown
  float speed_bps{0.0f};        // bytes/sec
  int eta_seconds{-1};          // -1 = unknown
  std::string status_line;
  std::function<void()> on_cancel{nullptr}; // nullptr = can't be stopped
};

void update(const download_state &state);
void clear();
download_state get_state();
void cancel();

struct question {
  std::uint32_t id{};
  std::string title;
  std::string message;
  // The menus highlight YES otherwise, which a stray Enter would accept
  bool starts_on_no{};
};

// A new question replaces the current one, which counts as a "no"
// It returns the question's ID.
std::uint32_t show_confirmation(const std::string &title,
                                const std::string &message,
                                std::function<void()> on_yes,
                                std::function<void()> on_no = {},
                                bool starts_on_no = false);
std::optional<question> get_question();
void answer(std::uint32_t id, bool yes);

// The game's menus call this each time they look for something to show, and say
// whether they manage to show questions
void native_ui_polled(bool can_ask);
bool overlay_shows_progress();
bool overlay_shows_question();
} // namespace downloads_ui
