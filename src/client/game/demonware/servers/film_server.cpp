#include <std_include.hpp>

#include "film_server.hpp"

#include "../films.hpp"

#include <charconv>
#include <fstream>

#include <utils/string.hpp>

namespace demonware {
namespace {
constexpr size_t max_request_size = 0x10000;
constexpr std::string_view request_end = "\r\n\r\n";

struct byte_range {
  uint64_t first;
  uint64_t last;
};

bool parse_number(const std::string_view text, uint64_t &value,
                  const int base) {
  const char *end = text.data() + text.size();
  const auto [parsed, error] = std::from_chars(text.data(), end, value, base);
  return error == std::errc{} && parsed == end;
}

// "GET /1a2b HTTP/1.1"
std::optional<uint64_t> parse_film_id(const std::string_view request) {
  constexpr std::string_view start = "GET /";
  if (!request.starts_with(start)) {
    return std::nullopt;
  }

  const std::string_view rest = request.substr(start.size());
  uint64_t id = 0;
  if (!parse_number(rest.substr(0, rest.find(' ')), id, 16)) {
    return std::nullopt;
  }
  return id;
}

// "Range: bytes=0-99", where the last byte is part of it
std::optional<byte_range> parse_range(const std::string &request) {
  constexpr std::string_view start = "\r\nrange: bytes=";
  const std::string lower = utils::string::to_lower(request);
  const size_t position = lower.find(start);
  if (position == std::string::npos) {
    return std::nullopt;
  }

  std::string_view value =
      std::string_view(lower).substr(position + start.size());
  value = value.substr(0, value.find("\r\n"));

  const size_t dash = value.find('-');
  byte_range range{};
  if (dash == std::string_view::npos ||
      !parse_number(value.substr(0, dash), range.first, 10) ||
      !parse_number(value.substr(dash + 1), range.last, 10)) {
    return std::nullopt;
  }
  return range;
}
} // namespace

std::string film_server::make_url(const uint64_t film_id) {
  return std::format("http://{}/{:x}", HOST, film_id);
}

void film_server::handle_connect() {
  this->received_.clear();
  this->discard_output();
}

void film_server::handle(const std::string &packet) {
  this->received_ += packet;

  size_t end = 0;
  while ((end = this->received_.find(request_end)) != std::string::npos) {
    const std::string request =
        this->received_.substr(0, end + request_end.size());
    this->received_.erase(0, request.size());
    this->answer(request);
  }

  if (this->received_.size() > max_request_size) {
    this->received_.clear();
  }
}

void film_server::answer(const std::string &request) {
  const std::optional<uint64_t> id = parse_film_id(request);
  const std::optional<films::film> film = id ? films::find(*id) : std::nullopt;
  std::ifstream file;
  if (film) {
    file.open(film->path, std::ios::binary);
  }

  if (!film || !file) {
    this->send("HTTP/1.1 404 Not Found\r\nContent-Length: 0\r\n\r\n");
    return;
  }

  const std::optional<byte_range> range = parse_range(request);
  const uint64_t first = range ? range->first : 0;
  // The game can ask for one byte too many
  const uint64_t last =
      std::min<uint64_t>(range ? range->last : film->size, film->size - 1);
  if (first > last) {
    this->send(std::format("HTTP/1.1 416 Range Not Satisfiable\r\n"
                           "Content-Range: bytes */{}\r\n"
                           "Content-Length: 0\r\n\r\n",
                           film->size));
    return;
  }

  std::string data(static_cast<size_t>(last - first + 1), '\0');
  file.seekg(static_cast<std::streamoff>(first));
  if (!file.read(data.data(), static_cast<std::streamsize>(data.size()))) {
    printf("[ Films ] Couldn't read %s\n", film->path.string().data());
    this->send(
        "HTTP/1.1 500 Internal Server Error\r\nContent-Length: 0\r\n\r\n");
    return;
  }

  printf("[ Films ] Loading %s, bytes %llu to %llu of %u\n",
         film->path.filename().string().data(), first, last, film->size);

  std::string reply = range ? std::format("HTTP/1.1 206 Partial Content\r\n"
                                          "Content-Range: bytes {}-{}/{}\r\n",
                                          first, last, film->size)
                            : std::string("HTTP/1.1 200 OK\r\n");
  reply += std::format("Content-Length: {}\r\n\r\n", data.size());
  this->send(reply + data);
}
} // namespace demonware
