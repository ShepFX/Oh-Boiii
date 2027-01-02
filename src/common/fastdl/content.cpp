#include "content.hpp"

#include <utils/cryptography.hpp>
#include <utils/io.hpp>
#include <utils/json.hpp>
#include <utils/string.hpp>

#include <algorithm>
#include <array>
#include <format>
#include <fstream>
#include <random>
#include <unordered_set>
#include <utility>

namespace fastdl {
namespace {
constexpr size_t MAX_FILES = 20'000;
constexpr size_t MAX_NAME_LENGTH = 200;
// Far more than any mod or map, and small enough to add up without overflow
constexpr uint64_t MAX_CONTENT_SIZE = 256ull * 1024 * 1024 * 1024;
constexpr size_t HASH_CHUNK_SIZE = 1024 * 1024;

std::string extension_of(const std::string_view name) {
  const size_t dot = name.find_last_of("./");
  return dot == std::string_view::npos || name[dot] != '.'
             ? std::string{}
             : utils::string::to_lower(std::string(name.substr(dot)));
}

std::string_view file_name_of(const std::string_view name) {
  return name.substr(name.find_last_of('/') + 1);
}

template <size_t N>
bool is_one_of(const std::string_view value,
               const std::array<std::string_view, N> &options) {
  return std::ranges::find(options, value) != options.end();
}

bool is_device_name(const std::string_view part) {
  const std::string stem =
      utils::string::to_lower(std::string(part.substr(0, part.find('.'))));
  return is_one_of(stem, std::to_array<std::string_view>(
                             {"con", "prn", "aux", "nul"})) ||
         (stem.size() == 4 &&
          (stem.starts_with("com") || stem.starts_with("lpt")) &&
          stem[3] >= '0' && stem[3] <= '9');
}

bool is_sha1(const std::string_view text) {
  return text.size() == 40 && std::ranges::all_of(text, [](const char c) {
           return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f');
         });
}

struct file_state {
  uint64_t size{};
  int64_t time{};
};

std::optional<file_state> state_of(const std::filesystem::path &file) {
  std::error_code ec;
  file_state state{};
  state.size = std::filesystem::file_size(file, ec);
  if (ec) {
    return std::nullopt;
  }
  state.time = static_cast<int64_t>(
      std::filesystem::last_write_time(file, ec).time_since_epoch().count());
  return ec ? std::nullopt : std::optional(state);
}

std::string key_of(const std::filesystem::path &file) {
  std::error_code ec;
  const std::u8string text =
      std::filesystem::absolute(file, ec).lexically_normal().generic_u8string();
  return {text.begin(), text.end()};
}
} // namespace

std::string write_manifest(const std::vector<content_file> &files) {
  rapidjson::StringBuffer buffer;
  rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
  writer.StartArray();
  for (const content_file &file : files) {
    writer.StartArray();
    writer.String(file.name.data(),
                  static_cast<rapidjson::SizeType>(file.name.size()));
    writer.Uint64(file.size);
    writer.String(file.sha1.data(),
                  static_cast<rapidjson::SizeType>(file.sha1.size()));
    writer.EndArray();
  }
  writer.EndArray();
  return {buffer.GetString(), buffer.GetSize()};
}

std::optional<std::vector<content_file>>
read_manifest(const std::string_view json) {
  rapidjson::Document doc;
  // Iterative, so deep nesting from a hostile server can't exhaust the stack
  doc.Parse<rapidjson::kParseIterativeFlag>(json.data(), json.size());
  if (doc.HasParseError() || !doc.IsArray() || doc.Empty() ||
      doc.Size() > MAX_FILES) {
    return std::nullopt;
  }

  std::vector<content_file> files;
  std::unordered_set<std::string> names;
  uint64_t total_size = 0;
  for (const rapidjson::Value &entry : doc.GetArray()) {
    if (!entry.IsArray() || entry.Size() < 3 || !entry[0].IsString() ||
        !entry[1].IsUint64() || !entry[2].IsString()) {
      return std::nullopt;
    }
    content_file file{
        .name = {entry[0].GetString(), entry[0].GetStringLength()},
        .size = entry[1].GetUint64(),
        .sha1 = utils::string::to_lower(
            {entry[2].GetString(), entry[2].GetStringLength()}),
    };
    if (!is_shareable(file.name) || !is_sha1(file.sha1) ||
        file.size > MAX_CONTENT_SIZE - total_size ||
        !names.insert(utils::string::to_lower(file.name)).second) {
      return std::nullopt;
    }
    total_size += file.size;
    files.push_back(std::move(file));
  }
  return files;
}

bool is_safe_name(const std::string_view name) {
  if (name.empty() || name.size() > MAX_NAME_LENGTH ||
      std::ranges::any_of(name, [](const char c) {
        return static_cast<unsigned char>(c) < 0x20 ||
               std::string_view("\\:*?\"<>|\x7f").contains(c);
      })) {
    return false;
  }
  for (const std::string_view part : utils::string::split(name, '/')) {
    // Windows drops trailing dots and spaces, which also covers "." and ".."
    if (part.empty() || part.ends_with('.') || part.ends_with(' ') ||
        is_device_name(part)) {
      return false;
    }
  }
  return !name.ends_with('/');
}

bool is_library(const std::string_view name) {
  return is_one_of(extension_of(name),
                   std::to_array<std::string_view>({".dll", ".asi", ".ocx"}));
}

bool has_program_code(const std::filesystem::path &file) {
  std::ifstream in(file, std::ios::binary);
  std::array<char, 2> start{};
  return in.read(start.data(), start.size()) && start[0] == 'M' &&
         start[1] == 'Z';
}

bool is_shareable(const std::string_view name) {
  const std::string file_name =
      utils::string::to_lower(std::string(file_name_of(name)));
  return is_safe_name(name) &&
         (is_one_of(file_name, std::to_array<std::string_view>(
                                   {"workshop.json", "assetlimits.txt",
                                    "assetpools.txt"})) ||
          is_one_of(extension_of(name),
                    std::to_array<std::string_view>(
                        {".ff",   ".fd",   ".xpak",   ".sabl", ".sabs", ".png",
                         ".jpg",  ".jpeg", ".dds",    ".ttf",  ".otf",  ".mkv",
                         ".webm", ".bik",  ".wav",    ".flac", ".ogg",  ".mp3",
                         ".lua",  ".dll",  ".vision", ".graph"})));
}

std::filesystem::path content_root(const std::filesystem::path &zone_folder) {
  return utils::string::to_lower(zone_folder.filename().string()) == "zone"
             ? zone_folder.parent_path()
             : zone_folder;
}

std::filesystem::path find_file(const std::filesystem::path &root,
                                const std::string_view name) {
  const auto in_root = [&root](const std::string_view relative) {
    return root / std::u8string(relative.begin(), relative.end());
  };
  constexpr std::string_view zone = "zone/";
  std::error_code ec;
  std::filesystem::path file = in_root(name);
  if (!std::filesystem::exists(file, ec) && name.starts_with(zone)) {
    std::filesystem::path flat = in_root(name.substr(zone.size()));
    if (std::filesystem::exists(flat, ec)) {
      return flat;
    }
  }
  return file;
}

hash_cache::hash_cache(std::filesystem::path storage)
    : storage_(std::move(storage)) {
  this->entries_ = this->read_storage();
}

std::unordered_map<std::string, hash_cache::entry>
hash_cache::read_storage() const {
  std::unordered_map<std::string, entry> entries;
  std::string json;
  rapidjson::Document doc;
  if (!utils::io::read_file(this->storage_, &json) ||
      doc.Parse(json.data(), json.size()).HasParseError() || !doc.IsObject()) {
    return entries;
  }
  for (const auto &member : doc.GetObject()) {
    const rapidjson::Value &value = member.value;
    if (value.IsArray() && value.Size() == 3 && value[0].IsUint64() &&
        value[1].IsInt64() && value[2].IsString()) {
      entries[member.name.GetString()] = {
          value[0].GetUint64(), value[1].GetInt64(), value[2].GetString()};
    }
  }
  return entries;
}

std::string hash_cache::get(const std::filesystem::path &file,
                            const std::stop_token &stop,
                            const std::function<void(uint64_t)> &on_bytes) {
  const std::optional<file_state> before = state_of(file);
  if (!before) {
    return {};
  }

  const std::string key = key_of(file);
  {
    const std::lock_guard lock(this->mutex_);
    const auto found = this->entries_.find(key);
    if (found != this->entries_.end() && found->second.size == before->size &&
        found->second.time == before->time) {
      if (on_bytes) {
        on_bytes(before->size);
      }
      return found->second.sha1;
    }
  }

  std::ifstream stream(file, std::ios::binary);
  if (!stream) {
    return {};
  }
  utils::cryptography::sha1::hasher hasher;
  std::string chunk(HASH_CHUNK_SIZE, '\0');
  while (stream) {
    if (stop.stop_requested()) {
      return {};
    }
    stream.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
    const size_t read = static_cast<size_t>(stream.gcount());
    hasher.update({chunk.data(), read});
    if (on_bytes) {
      on_bytes(read);
    }
  }

  // Not remembered, or trusted, if it was written to in the meantime
  const std::optional<file_state> after = state_of(file);
  if (!stream.eof() || !after || after->size != before->size ||
      after->time != before->time) {
    return {};
  }

  std::string sha1 = hasher.finish();
  const std::lock_guard lock(this->mutex_);
  this->entries_[key] = {before->size, before->time, sha1};
  this->changed_ = true;
  return sha1;
}

void hash_cache::put(const std::filesystem::path &file,
                     const std::string &sha1) {
  const std::optional<file_state> state = state_of(file);
  if (state) {
    const std::lock_guard lock(this->mutex_);
    this->entries_[key_of(file)] = {state->size, state->time, sha1};
    this->changed_ = true;
  }
}

void hash_cache::save() {
  const std::lock_guard lock(this->mutex_);
  if (!std::exchange(this->changed_, false)) {
    return;
  }

  // Several servers can share a game folder, and with it this file. Adds what
  // the others have hashed in the meantime.
  this->entries_.merge(this->read_storage());

  std::erase_if(this->entries_, [](const auto &item) {
    std::error_code ec;
    return !std::filesystem::exists(
        std::u8string(item.first.begin(), item.first.end()), ec);
  });

  rapidjson::StringBuffer buffer;
  rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
  writer.StartObject();
  for (const auto &[file, entry] : this->entries_) {
    writer.Key(file.data(), static_cast<rapidjson::SizeType>(file.size()));
    writer.StartArray();
    writer.Uint64(entry.size);
    writer.Int64(entry.time);
    writer.String(entry.sha1.data(),
                  static_cast<rapidjson::SizeType>(entry.sha1.size()));
    writer.EndArray();
  }
  writer.EndObject();

  // Moved into place in one go, so nobody can read half a file
  std::filesystem::path unfinished = this->storage_;
  unfinished += std::format(".{:08x}.tmp", std::random_device{}());
  std::error_code ec;
  if (utils::io::write_file(
          unfinished, std::string(buffer.GetString(), buffer.GetSize()))) {
    std::filesystem::rename(unfinished, this->storage_, ec);
  }
  std::filesystem::remove(unfinished, ec);
}
} // namespace fastdl
