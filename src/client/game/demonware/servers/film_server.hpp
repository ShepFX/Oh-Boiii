#pragma once

#include "tcp_server.hpp"

#include <filesystem>
#include <fstream>

namespace demonware {
// Takes the place of the web storage the game sends its Theater films to, and
// saves what is sent as files in the films folder. One upload at a time.
class film_server final : public tcp_server {
public:
  using tcp_server::tcp_server;

  static const std::filesystem::path &folder();
  static bool is_valid_name(std::string_view name);

private:
  enum class state { headers, body, chunk_size, chunk_end, trailers };

  void handle(const std::string &packet) override;
  void handle_connect() override;

  // Each returns false once it needs more data
  bool step();
  bool read_headers();
  bool read_body();
  bool read_chunk_size();
  bool read_chunk_end();
  bool read_trailers();

  bool read_line(std::string &line);
  void finish();
  void fail(const std::string &status);
  void reset();

  state state_ = state::headers;
  std::string received_;
  std::string name_;
  std::ofstream file_;
  uint64_t remaining_ = 0; // Of the body, or of the current chunk
  uint64_t total_ = 0;
  bool chunked_ = false;
};
} // namespace demonware
