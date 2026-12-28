#include <std_include.hpp>

#include "downloads_ui.hpp"

#include <game/game.hpp>

#include <utils/concurrency.hpp>

#include <chrono>

namespace downloads_ui {
namespace {
using clock = std::chrono::steady_clock;

// Loading a mod restarts the menus, which shouldn't bring up the overlay
constexpr std::chrono::seconds PROGRESS_GRACE{8};
constexpr std::chrono::milliseconds QUESTION_GRACE{1500};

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
  clock::time_point last_poll_for_questions;
};

utils::concurrency::container<ui_state> state_{};

void call(const std::function<void()> &callback) {
  if (callback) {
    callback();
  }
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
                                const bool starts_on_no) {
  std::function<void()> replaced;
  std::uint32_t id{};
  state_.access([&](ui_state &ui) {
    if (ui.question) {
      replaced = std::move(ui.question->on_no);
    }
    id = ++ui.last_id;
    ui.question = {{id, title, message, starts_on_no},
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
        return ui.question ? std::optional(ui.question->content) : std::nullopt;
      });
}

void answer(const std::uint32_t id, const bool yes) {
  std::function<void()> callback;
  state_.access([&](ui_state &ui) {
    if (ui.question && ui.question->content.id == id) {
      callback = std::move(yes ? ui.question->on_yes : ui.question->on_no);
      ui.question.reset();
    }
  });
  call(callback);
}

void native_ui_polled(const bool can_ask) {
  state_.access([can_ask](ui_state &ui) {
    ui.last_poll = clock::now();
    if (can_ask) {
      ui.last_poll_for_questions = ui.last_poll;
    }
  });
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
  return state_.access<bool>([](const ui_state &ui) {
    return ui.question && clock::now() - std::max(ui.last_poll_for_questions,
                                                  ui.question->asked) >
                              QUESTION_GRACE;
  });
}
} // namespace downloads_ui
