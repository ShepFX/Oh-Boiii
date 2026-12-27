#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <filesystem>
#include <list>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <unordered_map>

namespace utils::http {
struct hosted_file {
  // Served from memory when the path is empty
  std::filesystem::path path;
  std::string content;
  uint64_t size{};
};

// Percent-encodes a relative path for use in a URL, keeping the slashes
std::string encode_path(std::string_view path);
std::optional<std::string> decode_path(std::string_view path);

// A small read-only HTTP/1.1 server. It only knows the files it was given:
// a request is looked up by name and never turned into a path on disk.
class file_server {
public:
  file_server() = default;
  ~file_server();

  file_server(file_server &&) = delete;
  file_server(const file_server &) = delete;
  file_server &operator=(file_server &&) = delete;
  file_server &operator=(const file_server &) = delete;

  bool start(uint16_t port);
  void stop();
  bool is_running() const { return this->running_; }

  // Keys are the request paths, without the leading slash
  void publish(std::string name, hosted_file file);
  // Answers "try again shortly" for this name until it's published
  void announce(const std::string &name);
  // Takes back an announcement, so players get "not found". Does nothing and
  // returns false if the name isn't waiting to be published.
  bool withdraw(const std::string &name);

  // For all downloads together. 0 means no limit
  void set_bytes_per_second(uint64_t limit) { this->bytes_per_second_ = limit; }

private:
  using socket_t = uintptr_t;

  struct connection {
    std::thread thread;
    socket_t socket{};
    uint32_t address{};
    std::atomic_bool done{};
  };

  struct request {
    std::string method;
    std::string path;
    std::string range;
    bool keep_alive{true};
  };

  std::atomic_bool running_{};
  std::atomic<uint64_t> bytes_per_second_{};
  socket_t listener_{~socket_t{}};
  std::thread accept_thread_;

  // Only touched by the accept thread, and by stop() once that has ended
  std::list<connection> connections_;

  std::mutex files_mutex_;
  std::unordered_map<std::string, std::shared_ptr<const hosted_file>> files_;

  std::mutex rate_mutex_;
  std::chrono::steady_clock::time_point next_send_{};

  void accept_connections();
  void serve(connection &client);
  bool respond(socket_t socket, const request &request);
  bool send_file(socket_t socket, std::string header, const hosted_file &file,
                 uint64_t first, uint64_t length);
  bool send_all(socket_t socket, std::string_view data);
  void wait_for_bandwidth(size_t bytes);
};
} // namespace utils::http
