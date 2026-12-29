#include <std_include.hpp>

#include "films.hpp"

#include "byte_buffer.hpp"

#include <game/game.hpp>

#include <zlib.h>

#include <fstream>

namespace demonware::films {
namespace {
constexpr uint32_t marker = 0x3039;
// Starts with the marker, a checksum, and the size of the data packed and
// unpacked. The film's details are at the start of that data.
constexpr size_t block_header_size = 4 * sizeof(uint32_t);
constexpr size_t max_details_size = 0x1000;
constexpr uint8_t min_version = 4;
constexpr uint8_t max_version = 36;

struct cached_film {
  std::filesystem::file_time_type write_time;
  uint64_t size;
  std::optional<film> result;
};

// Small, because the menus don't keep every digit of large numbers. 0 stands
// for no film.
uint64_t get_id(const std::filesystem::path &path) {
  static std::map<std::filesystem::path, uint64_t> ids;
  return ids.try_emplace(path, ids.size() + 1).first->second;
}

// The first bytes of what `packed` unpacks to
std::string unpack_start(const std::string_view packed, const size_t size) {
  z_stream stream{};
  if (inflateInit2(&stream, -MAX_WBITS) != Z_OK) {
    return {};
  }

  std::string result(size, '\0');
  stream.next_in = reinterpret_cast<Bytef *>(const_cast<char *>(packed.data()));
  stream.avail_in = static_cast<uInt>(packed.size());
  stream.next_out = reinterpret_cast<Bytef *>(result.data());
  stream.avail_out = static_cast<uInt>(result.size());

  const int status = inflate(&stream, Z_SYNC_FLUSH);
  result.resize(status == Z_OK || status == Z_STREAM_END ? stream.total_out
                                                         : 0);
  inflateEnd(&stream);
  return result;
}

std::string read(std::ifstream &file, const uint64_t position,
                 const size_t size) {
  std::string data(size, '\0');
  file.clear();
  file.seekg(static_cast<std::streamoff>(position));
  file.read(data.data(), static_cast<std::streamsize>(size));
  data.resize(static_cast<size_t>(std::max<std::streamsize>(file.gcount(), 0)));
  return data;
}

bool read_details(std::ifstream &file, film &film) {
  const std::string block = read(file, 0, block_header_size + max_details_size);
  if (block.size() < block_header_size) {
    return false;
  }

  uint32_t block_marker = 0;
  std::memcpy(&block_marker, block.data(), sizeof(block_marker));
  if (block_marker != marker) {
    return false;
  }

  byte_buffer details(unpack_start(
      std::string_view(block).substr(block_header_size), max_details_size));
  details.set_use_data_types(false);

  uint8_t type = 0, version = 0, unknown = 0;
  char skipped[5]{}; // Holds the number of player slots
  char skipped_2[2]{};
  std::string unused, description;
  uint64_t original_id = 0;
  return details.read_ubyte(&type) && details.read_ubyte(&version) &&
         version >= min_version && version <= max_version &&
         details.read(sizeof(skipped), skipped) &&
         details.read_ubyte(&film.session_mode) &&
         details.read(sizeof(skipped_2), skipped_2) &&
         details.read_string(&film.gametype) &&
         details.read_string(&film.map) && details.read_string(&unused) &&
         details.read_string(&film.name) && details.read_string(&description) &&
         details.read_ubyte(&unknown) && details.read_uint64(&original_id) &&
         details.read_uint32(&film.create_time);
}

// A film ends with a footer, its size and the marker
bool read_duration(std::ifstream &file, film &film) {
  uint32_t end[2]{};
  if (film.size < sizeof(end)) {
    return false;
  }

  const uint64_t end_position = film.size - sizeof(end);
  const std::string end_data = read(file, end_position, sizeof(end));
  if (end_data.size() != sizeof(end)) {
    return false;
  }

  std::memcpy(end, end_data.data(), sizeof(end));
  uint32_t times[2]{};
  if (end[1] != marker || end[0] < sizeof(times) || end[0] > end_position) {
    return false;
  }

  const std::string footer = read(file, end_position - end[0], sizeof(times));
  if (footer.size() != sizeof(times)) {
    return false;
  }

  std::memcpy(times, footer.data(), sizeof(times));
  film.duration = times[1] - times[0];
  return times[1] > times[0];
}

std::optional<film> read_film(const std::filesystem::path &path,
                              const uint64_t size) {
  // The game counts in 32 bits
  if (size > std::numeric_limits<int32_t>::max()) {
    return std::nullopt;
  }

  film result{};
  result.id = get_id(path);
  result.path = path;
  result.size = static_cast<uint32_t>(size);

  std::ifstream file(path, std::ios::binary);
  if (!file || !read_details(file, result) || !read_duration(file, result)) {
    return std::nullopt;
  }
  return result;
}
} // namespace

const std::filesystem::path &folder() {
  static const std::filesystem::path path =
      game::get_game_path() / "boiii_players" / "user" / "demos";
  return path;
}

std::vector<film> list() {
  // Only the thread of the online services gets here
  static std::map<std::filesystem::path, cached_film> cache;

  std::map<std::filesystem::path, cached_film> found;
  std::error_code error;
  for (const auto &entry :
       std::filesystem::directory_iterator(folder(), error)) {
    if (entry.path().extension() != ".demo") {
      continue;
    }

    std::error_code entry_error;
    const auto write_time = entry.last_write_time(entry_error);
    const uint64_t size = entry.file_size(entry_error);
    if (entry_error) {
      continue;
    }

    const auto known = cache.find(entry.path());
    if (known != cache.end() && known->second.write_time == write_time &&
        known->second.size == size) {
      found.insert(*known);
      continue;
    }

    cached_film film{write_time, size, read_film(entry.path(), size)};
    if (!film.result) {
      printf("[ Films ] %s isn't a complete film, so Theater leaves it out\n",
             entry.path().filename().string().data());
    }
    found.emplace(entry.path(), std::move(film));
  }
  cache = std::move(found);

  std::vector<film> result;
  for (const auto &entry : cache) {
    if (entry.second.result) {
      result.push_back(*entry.second.result);
    }
  }
  std::ranges::stable_sort(result, std::ranges::greater{}, &film::create_time);
  return result;
}

std::optional<film> find(const uint64_t id) {
  for (film &film : list()) {
    if (film.id == id) {
      return std::move(film);
    }
  }
  return std::nullopt;
}
} // namespace demonware::films
