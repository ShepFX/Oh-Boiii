#include <winsock2.h>

#include <ws2tcpip.h>

#include "http_file_server.hpp"

#include <algorithm>
#include <charconv>
#include <fstream>
#include <optional>

namespace utils::http {
namespace {
constexpr size_t MAX_CONNECTIONS = 64;
// A player needs one. More are for those who share an address.
constexpr size_t MAX_CONNECTIONS_PER_ADDRESS = 4;
constexpr size_t MAX_HEADER_SIZE = 8 * 1024;
constexpr size_t CHUNK_SIZE = 64 * 1024;
constexpr DWORD RECEIVE_TIMEOUT_MS = 15'000;
constexpr DWORD SEND_TIMEOUT_MS = 30'000;
constexpr std::chrono::seconds HEADER_DEADLINE{15};
// A client that takes less than this for this long is holding up a connection
// somebody else could use
constexpr uint64_t MIN_BYTES_PER_SECOND = 16 * 1024;
constexpr std::chrono::seconds SLOW_CLIENT_DEADLINE{20};
// What was sent quickly only makes up for so much waiting afterwards
constexpr uint64_t MAX_SEND_CREDIT =
    2 * MIN_BYTES_PER_SECOND *
    static_cast<uint64_t>(SLOW_CLIENT_DEADLINE.count());

struct byte_range {
  uint64_t first{};
  uint64_t length{};
};

enum class range_result { none, valid, unsatisfiable };

bool equals_ignoring_case(const std::string_view a, const std::string_view b) {
  return std::ranges::equal(a, b, [](const char x, const char y) {
    return std::tolower(static_cast<unsigned char>(x)) ==
           std::tolower(static_cast<unsigned char>(y));
  });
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

bool parse_number(const std::string_view text, uint64_t &value) {
  const auto [end, error] =
      std::from_chars(text.data(), text.data() + text.size(), value);
  return error == std::errc{} && end == text.data() + text.size();
}

// Only a single "bytes=first-last" or "bytes=first-" range is supported.
// Anything else is ignored, which the standard allows, and gets the whole file.
range_result parse_range(std::string_view header, const uint64_t size,
                         byte_range &range) {
  constexpr std::string_view unit = "bytes=";
  if (!header.starts_with(unit)) {
    return range_result::none;
  }
  header.remove_prefix(unit.size());

  const size_t dash = header.find('-');
  uint64_t first{};
  if (dash == std::string_view::npos || dash == 0 ||
      !parse_number(header.substr(0, dash), first)) {
    return range_result::none;
  }

  uint64_t last = size ? size - 1 : 0;
  const std::string_view last_text = header.substr(dash + 1);
  if (!last_text.empty()) {
    uint64_t requested{};
    if (!parse_number(last_text, requested) || requested < first) {
      return range_result::none;
    }
    last = std::min(last, requested);
  }

  if (first >= size) {
    return range_result::unsatisfiable;
  }
  range = {first, last - first + 1};
  return range_result::valid;
}

std::string make_header(const std::string_view status, const uint64_t length,
                        const std::string_view extra, const bool keep_alive) {
  std::string header = "HTTP/1.1 ";
  header += status;
  header += "\r\nContent-Length: " + std::to_string(length);
  header += "\r\nContent-Type: application/octet-stream";
  header += "\r\nAccept-Ranges: bytes\r\n";
  header += extra;
  header += keep_alive ? "Connection: keep-alive\r\n\r\n"
                       : "Connection: close\r\n\r\n";
  return header;
}
} // namespace

std::string encode_path(const std::string_view path) {
  constexpr char hex[] = "0123456789ABCDEF";
  std::string encoded;
  encoded.reserve(path.size());
  for (const char c : path) {
    const auto byte = static_cast<unsigned char>(c);
    if ((byte < 0x80 && std::isalnum(byte)) || c == '-' || c == '_' ||
        c == '.' || c == '~' || c == '/') {
      encoded += c;
    } else {
      encoded += '%';
      encoded += hex[byte >> 4];
      encoded += hex[byte & 0xF];
    }
  }
  return encoded;
}

std::optional<std::string> decode_path(const std::string_view path) {
  std::string decoded;
  decoded.reserve(path.size());
  for (size_t i = 0; i < path.size(); ++i) {
    if (path[i] != '%') {
      decoded += path[i];
      continue;
    }
    unsigned int byte{};
    if (path.size() - i < 3) {
      return std::nullopt;
    }
    const auto [end, error] =
        std::from_chars(path.data() + i + 1, path.data() + i + 3, byte, 16);
    if (error != std::errc{} || end != path.data() + i + 3) {
      return std::nullopt;
    }
    decoded += static_cast<char>(byte);
    i += 2;
  }
  return decoded;
}

file_server::~file_server() { this->stop(); }

bool file_server::start(const uint16_t port) {
  if (this->running_) {
    return true;
  }

  WSADATA data{};
  if (WSAStartup(MAKEWORD(2, 2), &data) != 0) {
    return false;
  }

  const SOCKET listener = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
  if (listener == INVALID_SOCKET) {
    WSACleanup();
    return false;
  }

  // Stops another program from taking over the port while it's in use
  const BOOL exclusive = TRUE;
  setsockopt(listener, SOL_SOCKET, SO_EXCLUSIVEADDRUSE,
             reinterpret_cast<const char *>(&exclusive), sizeof(exclusive));

  sockaddr_in address{};
  address.sin_family = AF_INET;
  address.sin_addr.s_addr = htonl(INADDR_ANY);
  address.sin_port = htons(port);
  if (bind(listener, reinterpret_cast<const sockaddr *>(&address),
           sizeof(address)) == SOCKET_ERROR ||
      listen(listener, SOMAXCONN) == SOCKET_ERROR) {
    closesocket(listener);
    WSACleanup();
    return false;
  }

  this->listener_ = listener;
  this->running_ = true;
  this->accept_thread_ = std::thread([this] { this->accept_connections(); });
  return true;
}

void file_server::stop() {
  if (!this->running_.exchange(false)) {
    return;
  }

  closesocket(this->listener_);
  this->accept_thread_.join();

  // The accept thread is gone, so nothing else adds or removes connections
  for (connection &client : this->connections_) {
    if (!client.done) {
      shutdown(client.socket, SD_BOTH);
    }
  }
  for (connection &client : this->connections_) {
    client.thread.join();
    closesocket(client.socket);
  }
  this->connections_.clear();
  WSACleanup();
}

void file_server::publish_folder(
    const std::string &folder,
    std::unordered_map<std::string, hosted_file> files) {
  const std::string prefix = folder + "/";
  std::unordered_map<std::string, std::shared_ptr<const hosted_file>> entries;
  for (auto &[name, file] : files) {
    entries[prefix + name] =
        std::make_shared<const hosted_file>(std::move(file));
  }

  const std::scoped_lock lock(this->files_mutex_);
  std::erase_if(this->files_, [&prefix](const auto &entry) {
    return entry.first.starts_with(prefix);
  });
  for (auto &[name, entry] : entries) {
    this->files_[name] = std::move(entry);
  }
}

void file_server::keep_folders(const std::vector<std::string> &folders) {
  const std::scoped_lock lock(this->files_mutex_);
  std::erase_if(this->files_, [&folders](const auto &entry) {
    return std::ranges::none_of(folders, [&entry](const std::string &folder) {
      return entry.first.size() > folder.size() &&
             entry.first.starts_with(folder) &&
             entry.first[folder.size()] == '/';
    });
  });
}

bool file_server::is_published(const std::string &name) {
  const std::scoped_lock lock(this->files_mutex_);
  const auto entry = this->files_.find(name);
  return entry != this->files_.end() && entry->second;
}

void file_server::announce(const std::string &name) {
  const std::scoped_lock lock(this->files_mutex_);
  this->files_.try_emplace(name, nullptr);
}

bool file_server::withdraw(const std::string &name) {
  const std::scoped_lock lock(this->files_mutex_);
  const auto entry = this->files_.find(name);
  if (entry == this->files_.end() || entry->second) {
    return false;
  }
  this->files_.erase(entry);
  return true;
}

void file_server::accept_connections() {
  while (this->running_) {
    sockaddr_in address{};
    int length = sizeof(address);
    const SOCKET accepted = accept(
        this->listener_, reinterpret_cast<sockaddr *>(&address), &length);
    if (accepted == INVALID_SOCKET) {
      // A client can hang up before it's accepted, which isn't our problem
      std::this_thread::sleep_for(std::chrono::milliseconds(10));
      continue;
    }

    std::erase_if(this->connections_, [](connection &client) {
      if (!client.done) {
        return false;
      }
      client.thread.join();
      closesocket(client.socket);
      return true;
    });

    const uint32_t remote = address.sin_addr.s_addr;
    if (this->connections_.size() >= MAX_CONNECTIONS) {
      // The one that has been open longest without asking for anything. It
      // can connect again when it wants more.
      const auto idle = std::ranges::find_if(
          this->connections_,
          [](const connection &client) { return client.idle.load(); });
      if (idle != this->connections_.end()) {
        shutdown(idle->socket, SD_BOTH);
        idle->thread.join();
        closesocket(idle->socket);
        this->connections_.erase(idle);
      }
    }
    if (this->connections_.size() >= MAX_CONNECTIONS ||
        std::ranges::count(this->connections_, remote, &connection::address) >=
            static_cast<ptrdiff_t>(MAX_CONNECTIONS_PER_ADDRESS)) {
      closesocket(accepted);
      continue;
    }

    setsockopt(accepted, SOL_SOCKET, SO_RCVTIMEO,
               reinterpret_cast<const char *>(&RECEIVE_TIMEOUT_MS),
               sizeof(RECEIVE_TIMEOUT_MS));
    setsockopt(accepted, SOL_SOCKET, SO_SNDTIMEO,
               reinterpret_cast<const char *>(&SEND_TIMEOUT_MS),
               sizeof(SEND_TIMEOUT_MS));

    // Otherwise the end of each file can wait for the player to confirm the
    // rest
    const BOOL no_delay = TRUE;
    setsockopt(accepted, IPPROTO_TCP, TCP_NODELAY,
               reinterpret_cast<const char *>(&no_delay), sizeof(no_delay));

    connection &client = this->connections_.emplace_back();
    client.socket = accepted;
    client.address = remote;
    client.thread = std::thread([this, &client] {
      try {
        this->serve(client);
      } catch (const std::exception &) {
        // Out of memory or a file error. Dropping the client is enough
      }
      shutdown(client.socket, SD_BOTH);
      client.done = true;
    });
  }
}

void file_server::serve(connection &client) {
  std::string buffer;
  while (this->running_) {
    const auto deadline = std::chrono::steady_clock::now() + HEADER_DEADLINE;
    client.idle = buffer.empty();
    size_t header_end{};
    while ((header_end = buffer.find("\r\n\r\n")) == std::string::npos) {
      if (buffer.size() > MAX_HEADER_SIZE ||
          std::chrono::steady_clock::now() > deadline) {
        return;
      }
      char chunk[2048];
      const int received = recv(client.socket, chunk, sizeof(chunk), 0);
      if (received <= 0) {
        return;
      }
      client.idle = false;
      buffer.append(chunk, static_cast<size_t>(received));
    }

    const std::string header = buffer.substr(0, header_end);
    buffer.erase(0, header_end + 4);

    std::string_view rest = header;
    const auto next_line = [&rest] {
      const size_t end = rest.find("\r\n");
      const std::string_view line = rest.substr(0, end);
      rest = end == std::string_view::npos ? std::string_view{}
                                           : rest.substr(end + 2);
      return line;
    };

    const std::string_view request_line = next_line();
    const size_t method_end = request_line.find(' ');
    const size_t target_end = request_line.rfind(' ');
    request parsed{};
    if (method_end == std::string_view::npos || target_end <= method_end) {
      parsed.keep_alive = false;
      parsed.method = "invalid";
    } else {
      parsed.method = request_line.substr(0, method_end);
      std::string_view target =
          request_line.substr(method_end + 1, target_end - method_end - 1);
      target = target.substr(0, target.find('?'));
      if (target.starts_with('/')) {
        target.remove_prefix(1);
      }
      parsed.path = decode_path(target).value_or("");
      parsed.keep_alive = request_line.ends_with("HTTP/1.1");
    }

    while (!rest.empty()) {
      const std::string_view line = next_line();
      const size_t colon = line.find(':');
      if (colon == std::string_view::npos) {
        continue;
      }
      const std::string_view name = line.substr(0, colon);
      const std::string_view value = trim(line.substr(colon + 1));
      if (equals_ignoring_case(name, "Range")) {
        parsed.range = value;
      } else if (equals_ignoring_case(name, "Connection") &&
                 equals_ignoring_case(value, "close")) {
        parsed.keep_alive = false;
      }
    }

    if (!this->respond(client, parsed) || !parsed.keep_alive) {
      return;
    }
  }
}

bool file_server::respond(connection &client, const request &request) {
  const bool head = request.method == "HEAD";
  if (!head && request.method != "GET") {
    // The request may have a body, so the connection can't be reused
    this->send_all(client, make_header("405 Method Not Allowed", 0,
                                       "Allow: GET, HEAD\r\n", false));
    return false;
  }

  std::shared_ptr<const hosted_file> file;
  bool known{};
  {
    const std::scoped_lock lock(this->files_mutex_);
    const auto entry = this->files_.find(request.path);
    known = entry != this->files_.end();
    if (known) {
      file = entry->second;
    }
  }
  if (!known) {
    return this->send_all(
        client, make_header("404 Not Found", 0, "", request.keep_alive));
  }
  if (!file) {
    return this->send_all(client, make_header("503 Service Unavailable", 0,
                                              "Retry-After: 2\r\n",
                                              request.keep_alive));
  }

  byte_range range{0, file->size};
  const range_result result = parse_range(request.range, file->size, range);
  if (result == range_result::unsatisfiable) {
    return this->send_all(client,
                          make_header("416 Range Not Satisfiable", 0,
                                      "Content-Range: bytes */" +
                                          std::to_string(file->size) + "\r\n",
                                      request.keep_alive));
  }

  std::string status = "200 OK";
  std::string extra;
  if (result == range_result::valid) {
    status = "206 Partial Content";
    extra = "Content-Range: bytes " + std::to_string(range.first) + "-" +
            std::to_string(range.first + range.length - 1) + "/" +
            std::to_string(file->size) + "\r\n";
  }

  std::string header =
      make_header(status, range.length, extra, request.keep_alive);
  return head ? this->send_all(client, header)
              : this->send_file(client, std::move(header), *file, range.first,
                                range.length);
}

// The header goes out together with the start of the file, so a small file fits
// in one packet
bool file_server::send_file(connection &client, std::string header,
                            const hosted_file &file, const uint64_t first,
                            uint64_t length) {
  if (file.path.empty()) {
    this->wait_for_bandwidth(static_cast<size_t>(length));
    header.append(file.content, static_cast<size_t>(first),
                  static_cast<size_t>(length));
    return this->send_all(client, header);
  }

  std::ifstream stream(file.path, std::ios::binary);
  stream.seekg(static_cast<std::streamoff>(first));

  std::string chunk = std::move(header);
  do {
    const size_t header_size = chunk.size();
    const size_t wanted =
        static_cast<size_t>(std::min<uint64_t>(length, CHUNK_SIZE));
    chunk.resize(header_size + wanted);
    stream.read(chunk.data() + header_size,
                static_cast<std::streamsize>(wanted));
    if (static_cast<size_t>(stream.gcount()) != wanted) {
      // The file changed on disk. Closing early tells the client it's cut off
      return false;
    }
    this->wait_for_bandwidth(wanted);
    if (!this->send_all(client, chunk)) {
      return false;
    }
    chunk.clear();
    length -= wanted;
  } while (length > 0 && this->running_);
  return length == 0;
}

bool file_server::send_all(connection &client, std::string_view data) {
  while (!data.empty()) {
    const auto started = std::chrono::steady_clock::now();
    const int sent =
        send(client.socket, data.data(),
             static_cast<int>(std::min<size_t>(data.size(), CHUNK_SIZE)), 0);
    if (sent <= 0) {
      return false;
    }
    data.remove_prefix(static_cast<size_t>(sent));

    // The timeout of send starts over with every call, so a client could take
    // days for one file. Only the time send was held up counts, which leaves
    // out the rate limit and small files.
    client.send_time += std::chrono::steady_clock::now() - started;
    client.sent = std::min<uint64_t>(client.sent + static_cast<uint64_t>(sent),
                                     MAX_SEND_CREDIT);
    if (client.send_time >= SLOW_CLIENT_DEADLINE) {
      const double seconds =
          std::chrono::duration<double>(client.send_time).count();
      if (static_cast<double>(client.sent) <
          seconds * static_cast<double>(MIN_BYTES_PER_SECOND)) {
        return false;
      }
      client.send_time = {};
      client.sent = 0;
    }
  }
  return true;
}

void file_server::wait_for_bandwidth(const size_t bytes) {
  const uint64_t limit = this->bytes_per_second_;
  if (limit == 0) {
    return;
  }

  std::chrono::steady_clock::time_point turn;
  {
    const std::scoped_lock lock(this->rate_mutex_);
    turn = std::max(this->next_send_, std::chrono::steady_clock::now());
    this->next_send_ =
        turn + std::chrono::microseconds(bytes * 1'000'000 / limit);
  }
  while (this->running_ && std::chrono::steady_clock::now() < turn) {
    std::this_thread::sleep_for(std::min<std::chrono::steady_clock::duration>(
        turn - std::chrono::steady_clock::now(),
        std::chrono::milliseconds(200)));
  }
}
} // namespace utils::http
