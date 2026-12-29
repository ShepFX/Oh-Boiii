#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace fastdl {
struct content_file {
  // Relative to the content folder, with forward slashes
  std::string name;
  uint64_t size{};
  std::string sha1;
};

// [["zone/zm_map.ff", 1234, "<sha1>"], ...]
std::string write_manifest(const std::vector<content_file> &files);
// Fails on the first entry that isn't valid, as the content would be incomplete
// without it
std::optional<std::vector<content_file>> read_manifest(std::string_view json);

// Whether the name stays inside the folder it's placed in on every system
bool is_safe_name(std::string_view name);
// Libraries are part of some mods, and run as code on the player's PC
bool is_library(std::string_view name);
// Whether Windows could run the file as code, whatever it's called
bool has_program_code(const std::filesystem::path &file);
// Whether a server shares this file. Everything the game needs from a player is
// listed, so configs and scripts, which can hold passwords, stay private.
bool is_shareable(std::string_view name);

// The folder that holds "zone", given the folder with the zone files. Steam
// keeps workshop items without a "zone" folder.
std::filesystem::path content_root(const std::filesystem::path &zone_folder);
// Finds a manifest name in a content folder with or without "zone"
std::filesystem::path find_file(const std::filesystem::path &root,
                                std::string_view name);

// Remembers the hashes of files until they change, as hashing a map can take
// a while. Safe to use from several threads.
class hash_cache {
public:
  explicit hash_cache(std::filesystem::path storage);

  // Empty if the file can't be read or a stop is requested. The callback gets
  // the number of bytes that were just processed.
  std::string get(const std::filesystem::path &file,
                  const std::stop_token &stop = {},
                  const std::function<void(uint64_t)> &on_bytes = {});
  void put(const std::filesystem::path &file, const std::string &sha1);
  void save();

private:
  struct entry {
    uint64_t size{};
    int64_t time{};
    std::string sha1;
  };

  std::filesystem::path storage_;
  std::mutex mutex_;
  std::unordered_map<std::string, entry> entries_;

  std::unordered_map<std::string, entry> read_storage() const;
  bool changed_{};
};
} // namespace fastdl
