#include <std_include.hpp>

#include "film_server.hpp"

#include <charconv>

#include <utils/io.hpp>
#include <utils/string.hpp>

namespace demonware {
namespace {
constexpr size_t max_header_size = 0x10000;

bool parse_number(const std::string_view text, uint64_t &value,
                  const int base) {
  const char *end = text.data() + text.size();
  const auto [parsed, error] = std::from_chars(text.data(), end, value, base);
  return error == std::errc{} && parsed == end;
}

std::string_view trim(std::string_view text) {
  while (!text.empty() && (text.front() == ' ' || text.front() == '\t')) {
    text.remove_prefix(1);
  }
  while (!text.empty() && (text.back() == ' ' || text.back() == '\t')) {
    text.remove_suffix(1);
  }
  return text;
}
} // namespace

const std::filesystem::path &film_server::folder() {
  static const std::filesystem::path path = "boiii_players/user/demos";
  return path;
}

bool film_server::is_valid_name(const std::string_view name) {
  return !name.empty() && name.size() < 128 && name.front() != '.' &&
         std::ranges::all_of(
             name,
             [](const char c) {
               return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                      (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                      c == '.';
             });
}

void film_server::handle_connect() {
  if (file_.is_open()) {
    printf("[ Films ] The upload of %s was cut off, so it wasn't saved\n",
           name_.data());
  }

  this->received_.clear();
  this->discard_output();
  this->reset();
}

void film_server::handle(const std::string &packet) {
  this->received_ += packet;
  while (this->step()) {
  }
}

bool film_server::step() {
  switch (this->state_) {
  case state::headers:
    return this->read_headers();
  case state::body:
    return this->read_body();
  case state::chunk_size:
    return this->read_chunk_size();
  case state::chunk_end:
    return this->read_chunk_end();
  case state::trailers:
    return this->read_trailers();
  }
  return false;
}

bool film_server::read_headers() {
  const size_t end = this->received_.find("\r\n\r\n");
  if (end == std::string::npos) {
    if (this->received_.size() > max_header_size) {
      this->fail("431 Request Header Fields Too Large");
    }
    return false;
  }

  const std::vector<std::string> lines =
      utils::string::split(this->received_.substr(0, end), '\n');
  this->received_.erase(0, end + 4);

  // "PUT /name HTTP/1.1"
  const std::vector<std::string> request =
      utils::string::split(lines.empty() ? "" : lines.front(), ' ');
  if (request.size() < 2 || request[0] != "PUT") {
    this->fail("405 Method Not Allowed");
    return false;
  }

  this->name_ = request[1].substr(request[1].find_last_of('/') + 1);
  if (!is_valid_name(this->name_)) {
    this->name_.clear();
    this->fail("400 Bad Request");
    return false;
  }

  bool has_length = false, wants_continue = false;
  for (size_t i = 1; i < lines.size(); ++i) {
    std::string line = utils::string::to_lower(lines[i]);
    if (line.ends_with('\r')) {
      line.pop_back();
    }

    const size_t colon = line.find(':');
    if (colon == std::string::npos) {
      continue;
    }

    const std::string_view header = std::string_view(line).substr(0, colon);
    const std::string_view value =
        trim(std::string_view(line).substr(colon + 1));
    if (header == "transfer-encoding") {
      this->chunked_ = value == "chunked";
    } else if (header == "content-length") {
      has_length = parse_number(value, this->remaining_, 10);
    } else if (header == "expect") {
      wants_continue = value == "100-continue";
    }
  }

  if (!this->chunked_ && !has_length) {
    this->fail("411 Length Required");
    return false;
  }

  utils::io::create_directory(folder());
  this->file_.open(folder() / (this->name_ + ".part"),
                   std::ios::binary | std::ios::trunc);
  if (!this->file_) {
    printf("[ Films ] Couldn't create a file for %s in %s\n",
           this->name_.data(), folder().string().data());
    this->fail("500 Internal Server Error");
    return false;
  }

  if (wants_continue) {
    this->send("HTTP/1.1 100 Continue\r\n\r\n");
  }

  this->state_ = this->chunked_ ? state::chunk_size : state::body;
  return true;
}

bool film_server::read_body() {
  const size_t count = static_cast<size_t>(
      std::min<uint64_t>(this->remaining_, this->received_.size()));
  this->file_.write(this->received_.data(),
                    static_cast<std::streamsize>(count));
  this->received_.erase(0, count);
  this->remaining_ -= count;
  this->total_ += count;

  if (this->remaining_ > 0) {
    return false;
  }

  if (this->chunked_) {
    this->state_ = state::chunk_end;
  } else {
    this->finish();
  }
  return true;
}

bool film_server::read_chunk_size() {
  std::string line;
  if (!this->read_line(line)) {
    return false;
  }

  // Anything after a semicolon is an extension, and has no use here
  if (!parse_number(trim(std::string_view(line).substr(0, line.find(';'))),
                    this->remaining_, 16)) {
    this->fail("400 Bad Request");
    return false;
  }

  this->state_ = this->remaining_ > 0 ? state::body : state::trailers;
  return true;
}

bool film_server::read_chunk_end() {
  std::string line;
  if (!this->read_line(line)) {
    return false;
  }

  this->state_ = state::chunk_size;
  return true;
}

bool film_server::read_trailers() {
  std::string line;
  if (!this->read_line(line)) {
    return false;
  }

  if (line.empty()) {
    this->finish();
  }
  return true;
}

bool film_server::read_line(std::string &line) {
  const size_t end = this->received_.find("\r\n");
  if (end == std::string::npos) {
    return false;
  }

  line = this->received_.substr(0, end);
  this->received_.erase(0, end + 2);
  return true;
}

void film_server::finish() {
  this->file_.close();
  const bool written = !this->file_.fail();

  const std::filesystem::path target = folder() / this->name_;
  std::error_code error;
  if (written) {
    std::filesystem::rename(folder() / (this->name_ + ".part"), target, error);
  }

  if (!written || error) {
    printf("[ Films ] Couldn't save %s\n", target.string().data());
    this->fail("500 Internal Server Error");
    return;
  }

  printf("[ Films ] Saved %s (%.1f MB)\n", target.string().data(),
         static_cast<double>(this->total_) / (1024.0 * 1024.0));
  this->send("HTTP/1.1 200 OK\r\nContent-Length: 0\r\n\r\n");
  this->reset();
}

void film_server::fail(const std::string &status) {
  this->send("HTTP/1.1 " + status +
             "\r\nContent-Length: 0\r\nConnection: close\r\n\r\n");
  this->received_.clear();
  this->reset();
}

// Drops an unfinished upload
void film_server::reset() {
  if (this->file_.is_open()) {
    this->file_.close();
  }
  this->file_.clear();

  if (!this->name_.empty()) {
    std::error_code error;
    std::filesystem::remove(folder() / (this->name_ + ".part"), error);
  }

  this->state_ = state::headers;
  this->name_.clear();
  this->remaining_ = 0;
  this->total_ = 0;
  this->chunked_ = false;
}
} // namespace demonware
