#include <std_include.hpp>

#include "bundled_data.hpp"
#include "resource.hpp"

#include <game/game.hpp>

#include <utils/cryptography.hpp>
#include <utils/io.hpp>
#include <utils/named_mutex.hpp>
#include <utils/nt.hpp>
#include <utils/string.hpp>

namespace bundled_data {
namespace {
struct entry {
  std::string name;
  std::string_view data;
};

uint32_t read_u32(std::string_view &blob) {
  uint32_t value{};
  if (blob.size() < sizeof(value)) {
    throw std::runtime_error("The bundled data is damaged");
  }
  std::memcpy(&value, blob.data(), sizeof(value));
  blob.remove_prefix(sizeof(value));
  return value;
}

std::string_view read_block(std::string_view &blob) {
  const uint32_t size = read_u32(blob);
  if (blob.size() < size) {
    throw std::runtime_error("The bundled data is damaged");
  }
  const std::string_view block = blob.substr(0, size);
  blob.remove_prefix(size);
  return block;
}

// Written by generate_bundled_data() in premake5.lua
std::vector<entry> parse(std::string_view blob) {
  std::vector<entry> entries;
  while (!blob.empty()) {
    entry &added = entries.emplace_back();
    added.name = read_block(blob);
    added.data = read_block(blob);
  }
  return entries;
}

// The launcher's page can start programs and change settings, so it has to
// be the one from the exe. The scripts are there for players to change.
bool is_launcher_file(const std::string_view name) {
  return name.starts_with("launcher/") || name.starts_with("launcher\\");
}

void migrate_boiii_user_folder() {
  // Keeps the player's identity and settings when coming from boiii
  const std::filesystem::path target = game::get_appdata_path() / "user";
  const std::filesystem::path source =
      game::get_appdata_path().parent_path() / "boiii" / "user";
  std::error_code ec;
  if (!std::filesystem::exists(target, ec) &&
      std::filesystem::is_directory(source, ec)) {
    std::filesystem::create_directories(target.parent_path(), ec);
    std::filesystem::copy(source, target,
                          std::filesystem::copy_options::recursive, ec);
  }
}
} // namespace

void install() {
  static utils::named_mutex mutex{BRAND_FILE_NAME "-data-install"};
  const std::scoped_lock lock(mutex);

  migrate_boiii_user_folder();

  const std::string blob = utils::nt::load_resource(BUNDLED_DATA);
  if (blob.empty()) {
    throw std::runtime_error("The bundled data is missing from the exe");
  }

  const std::filesystem::path &folder = game::get_data_path();
  const std::filesystem::path state_file =
      game::get_appdata_path() / "user" / "bundled_data.txt";
  const std::string version = utils::cryptography::sha1::compute(blob, true);
  const std::vector<entry> entries = parse(blob);

  std::string state;
  utils::io::read_file(state_file, &state);
  std::vector<std::string> installed = utils::string::split(state, '\n');
  const bool same_version = !installed.empty() && installed[0] == version;
  if (same_version && std::ranges::all_of(entries, [&](const entry &item) {
        if (!is_launcher_file(item.name)) {
          return utils::io::file_exists(folder / item.name);
        }
        std::string existing;
        return utils::io::read_file(folder / item.name, &existing) &&
               existing == item.data;
      })) {
    return;
  }

  std::unordered_set<std::string> current;
  std::string new_state = version + "\n";
  for (const entry &item : entries) {
    const std::filesystem::path target = folder / item.name;
    std::string existing;
    const bool exists = utils::io::read_file(target, &existing);
    // Without a new version, a script that differs is the player's own work
    const bool keep =
        exists && (existing == item.data ||
                   (same_version && !is_launcher_file(item.name)));
    if (!keep && !utils::io::write_file(target, std::string(item.data))) {
      throw std::runtime_error("Failed to write " + target.string());
    }
    current.insert(item.name);
    new_state += item.name + "\n";
  }

  // Only files an earlier version installed are removed, never the player's own
  for (size_t i = 1; i < installed.size(); ++i) {
    if (!installed[i].empty() && !current.contains(installed[i])) {
      utils::io::remove_file(folder / installed[i]);
    }
  }

  utils::io::write_file(state_file, new_state);
}

bool is_original(const std::string &name, const std::string &data) {
  static const std::unordered_map<std::string, std::string> hashes = [] {
    std::unordered_map<std::string, std::string> result;
    const std::string blob = utils::nt::load_resource(BUNDLED_DATA);
    for (const entry &item : parse(blob)) {
      result.emplace(item.name, utils::cryptography::sha256::compute(
                                    std::string(item.data)));
    }
    return result;
  }();
  const auto found = hashes.find(name);
  return found != hashes.end() &&
         found->second == utils::cryptography::sha256::compute(data);
}
} // namespace bundled_data
