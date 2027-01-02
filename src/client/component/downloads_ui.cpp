#include <std_include.hpp>

#include "downloads_ui.hpp"

#include <game/game.hpp>

#include <server_browser/server_view.hpp>
#include <utils/concurrency.hpp>

#include <chrono>

namespace downloads_ui {
namespace {
using clock = std::chrono::steady_clock;

// Loading a mod restarts the menus, which shouldn't bring up the overlay
constexpr std::chrono::seconds PROGRESS_GRACE{8};
// A question can show up right under a click that was meant for the game
constexpr std::chrono::milliseconds ANSWER_DELAY{1000};
constexpr std::chrono::seconds ASK_AGAIN_DELAY{5};

struct pending_question {
  question content;
  std::function<void()> on_yes;
  std::function<void()> on_no;
  clock::time_point asked;
};

struct ui_state {
  download_state download;
  clock::time_point download_started;
  std::optional<pending_question> question;
  std::uint32_t last_id{};
  clock::time_point last_poll;
  std::optional<clock::time_point> last_declined;
};

utils::concurrency::container<ui_state> state_{};

void call(const std::function<void()> &callback) {
  if (callback) {
    callback();
  }
}

bool is_answerable(const pending_question &question) {
  return clock::now() - question.asked >= ANSWER_DELAY;
}
} // namespace

void update(const download_state &state) {
  state_.access([&](ui_state &ui) {
    if (!ui.download.active) {
      ui.download_started = clock::now();
    }
    ui.download = state;
  });
}

void clear() {
  state_.access([](ui_state &ui) { ui.download = {}; });
}

download_state get_state() {
  return state_.access<download_state>(
      [](const ui_state &ui) { return ui.download; });
}

void cancel() { call(get_state().on_cancel); }

std::uint32_t show_confirmation(const std::string &title,
                                const std::string &message,
                                std::function<void()> on_yes,
                                std::function<void()> on_no,
                                const bool /*starts_on_no*/) {
  std::function<void()> replaced;
  std::uint32_t id{};
  state_.access([&](ui_state &ui) {
    if (ui.question) {
      replaced = std::move(ui.question->on_no);
    }
    id = ++ui.last_id;
    ui.question = {{id, title, message, false},
                   std::move(on_yes),
                   std::move(on_no),
                   clock::now()};
  });
  call(replaced);
  return id;
}

std::optional<question> get_question() {
  return state_.access<std::optional<question>>(
      [](const ui_state &ui) -> std::optional<question> {
        if (!ui.question) {
          return std::nullopt;
        }
        question content = ui.question->content;
        content.answerable = is_answerable(*ui.question);
        return content;
      });
}

void answer(const std::uint32_t id, const bool yes) {
  std::function<void()> callback;
  state_.access([&](ui_state &ui) {
    if (ui.question && ui.question->content.id == id &&
        (!yes || is_answerable(*ui.question))) {
      callback = std::move(yes ? ui.question->on_yes : ui.question->on_no);
      ui.question.reset();
    }
  });
  call(callback);
}

bool ask_now(const std::string &title, const std::string &message) {
  // Another thread can get here while the question is open
  static std::atomic<bool> asking{false};
  const bool muted = state_.access<bool>([](const ui_state &ui) {
    return ui.last_declined &&
           clock::now() - *ui.last_declined < ASK_AGAIN_DELAY;
  });
  if (muted || asking.exchange(true)) {
    return false;
  }
  const bool yes = MessageBoxA(nullptr, message.c_str(), title.c_str(),
                               MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2 |
                                   MB_TOPMOST | MB_SETFOREGROUND) == IDYES;
  if (!yes) {
    state_.access([](ui_state &ui) { ui.last_declined = clock::now(); });
  }
  asking = false;
  return yes;
}

std::string shown_name(const std::string_view name) {
  std::string shown =
      server_browser::strip_colors(server_browser::clean_text(name, 64));
  // It mustn't look like our own text
  std::erase(shown, '"');
  return shown;
}

void native_ui_polled() {
  state_.access([](ui_state &ui) { ui.last_poll = clock::now(); });
}

bool overlay_shows_progress() {
  // A match has no room for it
  return game::com::Com_IsRunningUILevel() &&
         state_.access<bool>([](const ui_state &ui) {
           return ui.download.active && !ui.download.hidden &&
                  clock::now() - std::max(ui.last_poll, ui.download_started) >
                      PROGRESS_GRACE;
         });
}

bool overlay_shows_question() {
  return state_.access<bool>(
      [](const ui_state &ui) { return ui.question.has_value(); });
}
} // namespace downloads_ui
