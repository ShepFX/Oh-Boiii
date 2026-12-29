#include "scores.hpp"

#include <algorithm>
#include <charconv>
#include <format>
#include <map>

#include <utils/string.hpp>

namespace free_run {
namespace {
using namespace std::chrono_literals;

constexpr std::string_view PACKET_START = "\xff\xff\xff\xff";
constexpr std::string_view VERSION = "1";
constexpr std::chrono::milliseconds ANSWER_TIMEOUT = 700ms;
// The server takes one for at least 30 seconds
constexpr std::chrono::seconds NONCE_LIFETIME = 25s;
constexpr int READ_ATTEMPTS = 2;
constexpr size_t MAX_NAME_LENGTH = 32;
constexpr size_t MAX_PARTS = 64;
// The same as on the server
constexpr size_t MAX_GHOST_SIZE = 256 * 1024;
constexpr size_t GHOST_PART_SIZE = 720;
// There are many parts in a row, so one lost packet mustn't end it all
constexpr int GHOST_PART_ATTEMPTS = 4;

// Takes the text up to the next separator, and the separator
std::string_view take(std::string_view &text, const char separator = ' ') {
  const size_t end = std::min(text.find(separator), text.size());
  const std::string_view field = text.substr(0, end);
  text.remove_prefix(std::min(end + 1, text.size()));
  return field;
}

template <typename T> bool take_number(std::string_view &text, T &number) {
  const std::string_view field = take(text);
  const char *end = field.data() + field.size();
  const auto [parsed, error] = std::from_chars(field.data(), end, number);
  return error == std::errc{} && parsed == end && number >= 0;
}

bool read_row(std::string_view line, const int board, row &row) {
  row.result.board = board;
  if (!take_number(line, row.rank)) {
    return false;
  }
  row.player = take(line);
  if (!take_number(line, row.result.time) ||
      !take_number(line, row.result.faults) ||
      !take_number(line, row.result.retries) ||
      !take_number(line, row.result.bullets) || !take_number(line, row.date)) {
    return false;
  }
  row.name = clean_name(std::string(line));
  return row.rank > 0;
}

// The length of the UTF-8 character at the start of the text, or 0 if there
// isn't a valid one
size_t get_character_length(const std::string_view text) {
  const auto byte = [&](const size_t i) {
    return static_cast<uint8_t>(text[i]);
  };
  const uint8_t first = byte(0);
  const size_t length = first < 0x80                    ? 1
                        : first >= 0xC2 && first < 0xE0 ? 2
                        : first >= 0xE0 && first < 0xF0 ? 3
                        : first >= 0xF0 && first < 0xF5 ? 4
                                                        : 0;
  if (length == 0 || length > text.size()) {
    return 0;
  }
  for (size_t i = 1; i < length; ++i) {
    if ((byte(i) & 0xC0) != 0x80) {
      return 0;
    }
  }
  // Longer than needed, half of a surrogate pair, or past the last character
  if (length > 2) {
    const uint8_t second = byte(1);
    if ((first == 0xE0 && second < 0xA0) || (first == 0xED && second > 0x9F) ||
        (first == 0xF0 && second < 0x90) || (first == 0xF4 && second > 0x8F)) {
      return 0;
    }
  }
  return length;
}

std::string hash_ghost(const std::string &file) {
  return utils::string::to_lower(
      utils::cryptography::sha256::compute(file, true));
}
} // namespace

std::string get_player_key(const uint64_t player_id) {
  return utils::string::to_lower(
             utils::cryptography::sha256::compute(
                 std::format("Oh-Boiii leaderboard player\n{}", player_id),
                 true))
      .substr(0, 16);
}

std::string clean_name(const std::string &name) {
  std::string result;
  std::string_view left = name;
  while (!left.empty()) {
    const size_t length = get_character_length(left);
    const bool is_control =
        length == 1 && (static_cast<uint8_t>(left[0]) < ' ' || left[0] == 0x7f);
    if (length > 0 && !is_control) {
      if (result.size() + length > MAX_NAME_LENGTH) {
        break;
      }
      // Spaces go from both ends. Ones that aren't plain spaces count as
      // spaces too on the server, so they all become plain here
      const std::string_view character = left.substr(0, length);
      const bool is_space =
          character == "\u0085" || character == "\u00a0" ||
          character == "\u1680" || character == "\u2028" ||
          character == "\u2029" || character == "\u202f" ||
          character == "\u205f" || character == "\u3000" ||
          (character >= "\u2000" && character <= "\u200a" && length == 3);
      if (is_space) {
        result += ' ';
      } else {
        result += character;
      }
    }
    left.remove_prefix(std::max<size_t>(length, 1));
  }
  result.erase(0, std::min(result.find_first_not_of(' '), result.size()));
  result.erase(result.find_last_not_of(' ') + 1);
  return result;
}

std::optional<page> client::get_top(const int board, const int first_rank,
                                    const size_t count) {
  return ask_for_rows(
      "scoreTop", board,
      std::format("{} {}", first_rank, std::min(count, MAX_ROWS)));
}

std::optional<page>
client::get_players(const int board, const std::vector<uint64_t> &player_ids) {
  if (player_ids.empty()) {
    return page{};
  }
  std::string keys;
  for (size_t i = 0; i < std::min(player_ids.size(), MAX_PLAYERS); ++i) {
    keys += (i ? "," : "") + get_player_key(player_ids[i]);
  }
  return ask_for_rows("scorePlayers", board, keys);
}

std::optional<std::string> client::get_ticket(const int board,
                                              const uint64_t player_id) {
  std::string ticket;
  const std::scoped_lock lock(mutex_);
  if (!ask_with_nonce("scoreStart",
                      std::format("{} {}", board, get_player_key(player_id)),
                      "scoreTicket", [&](const std::string_view text) {
                        ticket = text;
                        return !ticket.empty() && ticket.size() <= 128 &&
                               ticket.find_first_of(" \n") == std::string::npos;
                      })) {
    return std::nullopt;
  }
  return ticket;
}

std::optional<submission>
client::submit(const run &run, const std::string &ticket,
               const std::string &name,
               const utils::cryptography::ecc::key &key) {
  const std::string clean = clean_name(name);
  const std::string message = std::format(
      "Oh-Boiii: my Free Run time\n{}\n{}\n{}\n{}\n{}\n{}\n{}", run.board,
      ticket, run.time, run.faults, run.retries, run.bullets, clean);
  const std::string signature = utils::string::dump_hex(
      utils::cryptography::ecc::sign_message(key, message), "");

  submission result{};
  const std::scoped_lock lock(mutex_);
  if (!ask_with_nonce(
          "scoreSubmit",
          std::format("{} {} {} {} {} {} {} {} {}", run.board, ticket, run.time,
                      run.faults, run.retries, run.bullets,
                      utils::string::dump_hex(key.get_public_key(), ""),
                      signature, clean),
          "scoreResult", [&](std::string_view text) {
            const std::string_view outcome = take(text);
            if (outcome == "refused") {
              result = {.refusal = std::string(text)};
              return true;
            }
            result = {.accepted = true, .improved = outcome == "saved"};
            return (outcome == "saved" || outcome == "slower") &&
                   take_number(text, result.rank);
          })) {
    return std::nullopt;
  }
  return result;
}

std::optional<shared_ghost_file>
client::get_ghost(const int board, const std::string &known_hash) {
  shared_ghost_file result{};
  size_t size = 0;
  const std::scoped_lock lock(mutex_);
  for (size_t number = 1; number == 1 || result.file.size() < size; ++number) {
    bool finished = false;
    std::string part;
    const auto read = [&](std::string_view text) {
      const std::string_view outcome = take(text);
      if (outcome == "none") {
        finished = true;
        return true;
      }
      const std::string_view hash = take(text);
      size_t whole_size{};
      size_t answered{};
      if (outcome != "data" || hash.size() != 64 ||
          !take_number(text, whole_size) || !take_number(text, answered) ||
          answered != number || whole_size == 0 ||
          whole_size > MAX_GHOST_SIZE) {
        return false;
      }
      if (number == 1) {
        result.hash = hash;
        size = whole_size;
        finished = hash == known_hash;
      } else if (hash != result.hash) {
        // Someone was faster just now
        result = {};
        finished = true;
        return true;
      }
      part = utils::cryptography::base64::decode(std::string(text));
      return part.size() ==
             std::min(GHOST_PART_SIZE, size - (number - 1) * GHOST_PART_SIZE);
    };
    if (!ask_about_ghost("ghostGet", std::format("{} {}", board, number), read,
                         number == 1 ? 1 : GHOST_PART_ATTEMPTS)) {
      return std::nullopt;
    }
    if (finished) {
      return result;
    }
    result.file += part;
  }
  if (hash_ghost(result.file) != result.hash) {
    return std::nullopt;
  }
  return result;
}

bool client::send_ghost(const int board, const int64_t time,
                        const std::string &file,
                        const utils::cryptography::ecc::key &key) {
  const std::string hash = hash_ghost(file);
  const std::string signature = utils::string::dump_hex(
      utils::cryptography::ecc::sign_message(
          key, std::format("Oh-Boiii: my Free Run ghost\n{}\n{}\n{}", board,
                           time, hash)),
      "");
  std::string token;
  const std::scoped_lock lock(mutex_);
  if (!ask_about_ghost(
          "ghostOffer",
          std::format("{} {} {} {} {} {}", board, time, file.size(), hash,
                      utils::string::dump_hex(key.get_public_key(), ""),
                      signature),
          [&](std::string_view text) {
            const std::string_view outcome = take(text);
            token = outcome == "wanted" ? text : "";
            return outcome == "refused" || !token.empty();
          },
          1)) {
    return false;
  }
  if (token.empty()) {
    return true;
  }
  for (size_t at = 0; at < file.size(); at += GHOST_PART_SIZE) {
    const size_t number = at / GHOST_PART_SIZE + 1;
    bool refused = false;
    if (!ask_about_ghost(
            "ghostPart",
            std::format("{} {} {} {}", board, token, number,
                        utils::cryptography::base64::encode(
                            file.substr(at, GHOST_PART_SIZE))),
            [&](std::string_view text) {
              refused = take(text) == "refused";
              size_t answered{};
              return refused ||
                     (take_number(text, answered) && answered == number);
            },
            GHOST_PART_ATTEMPTS) ||
        refused) {
      return false;
    }
  }
  return true;
}

void client::forget_server() {
  const std::scoped_lock lock(mutex_);
  nonce_.clear();
}

// Every message starts with the version and a token of ours, and so does its
// answer. That tells it apart from late answers and other senders' packets
bool client::ask(const std::string &command, const std::string &details,
                 const std::string &answer, const reader &read,
                 const int attempts) {
  const std::string request = utils::cryptography::random::get_challenge();
  const std::string packet = std::format("{}{} {} {}{}", PACKET_START, command,
                                         VERSION, request, details);
  const std::string start =
      std::format("{}{} {} {} ", PACKET_START, answer, VERSION, request);
  for (int attempt = 0; attempt < attempts; ++attempt) {
    if (exchange_(
            packet,
            [&](std::string_view text) {
              if (!text.starts_with(start)) {
                return false;
              }
              text.remove_prefix(start.size());
              return read(text);
            },
            ANSWER_TIMEOUT)) {
      return true;
    }
  }
  return false;
}

bool client::refresh_nonce(const int attempts) {
  const clock::time_point asked = clock::now();
  if (!nonce_.empty() && asked - nonce_received_ < NONCE_LIFETIME) {
    return true;
  }
  nonce_received_ = asked;
  return ask(
      "scoreHello", "", "scoreNonce",
      [&](const std::string_view text) {
        nonce_ = text;
        return !nonce_.empty() && nonce_.size() <= 128;
      },
      attempts);
}

bool client::ask_with_nonce(const std::string &command,
                            const std::string &details,
                            const std::string &answer, const reader &read) {
  // The server doesn't answer a nonce it doesn't know, such as after a restart
  // or when our address changed. So the second try gets a new one
  for (int attempt = 0; attempt < READ_ATTEMPTS; ++attempt) {
    if (!refresh_nonce(attempt == 0 ? READ_ATTEMPTS : 1)) {
      nonce_.clear();
      return false;
    }
    if (ask(command, std::format(" {} {}", nonce_, details), answer, read, 1)) {
      return true;
    }
    nonce_.clear();
  }
  return false;
}

bool client::ask_about_ghost(const std::string &command,
                             const std::string &details, const reader &read,
                             const int attempts) {
  for (int attempt = 0; attempt < attempts; ++attempt) {
    if (ask_with_nonce(command, details, "ghostResult", read)) {
      return true;
    }
  }
  return false;
}

std::optional<page> client::ask_for_rows(const std::string &command,
                                         const int board,
                                         const std::string &details) {
  page result{};
  std::map<size_t, std::vector<row>> parts;
  const std::scoped_lock lock(mutex_);
  if (!ask_with_nonce(command, std::format("{} {}", board, details),
                      "scoreRows", [&](std::string_view text) {
                        std::string_view header = take(text, '\n');
                        int answered_board{};
                        size_t part{};
                        size_t part_count{};
                        if (!take_number(header, answered_board) ||
                            answered_board != board ||
                            !take_number(header, result.total) ||
                            !take_number(header, part) ||
                            !take_number(header, part_count) || part == 0 ||
                            part > part_count || part_count > MAX_PARTS) {
                          return false;
                        }
                        std::vector<row> &rows = parts[part];
                        rows.clear();
                        while (!text.empty()) {
                          row row{};
                          if (read_row(take(text, '\n'), board, row)) {
                            rows.push_back(std::move(row));
                          }
                        }
                        return parts.size() == part_count;
                      })) {
    return std::nullopt;
  }
  for (auto &[part, rows] : parts) {
    std::ranges::move(rows, std::back_inserter(result.rows));
  }
  return result;
}
} // namespace free_run
