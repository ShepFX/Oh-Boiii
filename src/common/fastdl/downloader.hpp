#pragma once

#include "content.hpp"

namespace fastdl {
struct content_item {
  // Below the server's base URL, such as "usermaps/zm_map"
  std::string remote_path;
  // Installed here when no existing folder matches the server's files
  std::filesystem::path target;
  // Folders that may hold this content already, best first
  std::vector<std::filesystem::path> existing;
};

enum class download_phase {
  connecting,
  // The server is still preparing its files
  waiting,
  checking,
  downloading,
  installing,
};

struct download_progress {
  download_phase phase{};
  std::string file;
  size_t file_index{};
  size_t file_count{};
  // Of the current phase
  uint64_t bytes_done{};
  uint64_t bytes_total{};
  // Over the network. Unlike bytes_done it leaves out what was there already,
  // and never goes down.
  uint64_t bytes_received{};
};

struct download_request {
  // Tried in order for each item
  std::vector<std::string> base_urls;
  std::vector<content_item> items;
  // Unfinished files are kept here, so a download can continue later
  std::filesystem::path staging;
  hash_cache *hashes{};

  std::function<void(const download_progress &)> report;
  // Asked before anything is downloaded if the content has libraries
  std::function<bool(const std::vector<std::string> &libraries)>
      allow_libraries;
  // Called before files in this folder are replaced
  std::function<bool(const std::filesystem::path &folder)> release_folder;
};

enum class download_outcome { ready, cancelled, failed };

struct item_result {
  // False if no server had a manifest for this item
  bool available{};
  bool changed{};
  // Where the matching files are
  std::filesystem::path folder;
};

struct download_result {
  download_outcome outcome{};
  std::string error;
  std::vector<item_result> items;
};

// Deletes unfinished files that nobody continued for two weeks
void remove_old_parts(const std::filesystem::path &staging);

// Brings the content in line with the server's. Blocks until that's done.
download_result download_content(const download_request &request,
                                 const std::stop_token &stop);
} // namespace fastdl
