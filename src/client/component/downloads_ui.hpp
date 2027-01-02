#pragma once
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <string_view>

// Download progress and yes/no questions. The game's own menus show progress,
// see data/ui_scripts/downloads. If those aren't there to do so, such as during
// a match or with -nouiscripts, the ImGui overlay does. Questions are only ever
// shown and answered in the overlay: the menus share their Lua VM with whatever
// mod is loaded, which must not be able to say yes for the player.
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
  // It can't be accepted right away, so a click meant for the game isn't a yes
  bool answerable{};
};

// A new question replaces the current one, which counts as a "no"
// It returns the question's ID. `starts_on_no` is no longer used, the overlay
// has no button that a key press could accept.
std::uint32_t show_confirmation(const std::string &title,
                                const std::string &message,
                                std::function<void()> on_yes,
                                std::function<void()> on_no = {},
                                bool starts_on_no = false);
std::optional<question> get_question();
// Not for anything a script can call
void answer(std::uint32_t id, bool yes);

// Asks in a message box of its own and waits for the answer, for things scripts
// do that can't be undone. After a "no" it stays quiet for a moment, so a
// script can't keep asking.
bool ask_now(const std::string &title, const std::string &message);

// A name someone else chose, made fit to be quoted in a question
std::string shown_name(std::string_view name);

// The game's menus call this each time they look for progress to show
void native_ui_polled();
bool overlay_shows_progress();
bool overlay_shows_question();
} // namespace downloads_ui
