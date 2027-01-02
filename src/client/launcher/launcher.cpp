#include <std_include.hpp>

#include <utils/compression.hpp>
#include <utils/http.hpp>
#include <utils/io.hpp>
#include <utils/nt.hpp>
#include <utils/properties.hpp>
#include <utils/string.hpp>

#include "component/auth.hpp"
#include "component/name.hpp"
#include "component/workshop/workshop.hpp"
#include "html/html_window.hpp"
#include "launcher.hpp"
#include "launcher_tasks.hpp"
#include "launcher_workshop.hpp"

// In case of clangd compilation
#if __has_include(<version.h>)
#include "version.h"
#else
#ifndef VERSION
#define VERSION "0"
#endif
#ifndef SHORTVERSION
#define SHORTVERSION "0"
#endif
#endif

#include <rapidjson/document.h>
#include <rapidjson/stringbuffer.h>
#include <rapidjson/writer.h>

#include <atomic>
#include <future>
#include <map>
#include <mutex>
#include <set>
#include <shlobj.h>
#include <shlwapi.h>
#include <thread>
#include <tlhelp32.h>

// XXH3 via single-header xxhash library (must be at file scope)
#define XXH_INLINE_ALL
#include "xxhash.h"

namespace launcher {
namespace {
const std::filesystem::path &get_steam_workshop_path();

const std::filesystem::path &get_binds_file() {
  static const std::filesystem::path result =
      game::get_game_path() / "boiii_players" / "user" / "binds.cfg";
  return result;
}

// The page and the JSON it reads use UTF-8, which isn't what a path converts to
std::string path_to_utf8(const std::filesystem::path &path) {
  const std::u8string text = path.u8string();
  return {text.begin(), text.end()};
}

std::filesystem::path path_from_utf8(const std::string &text) {
  return std::u8string(text.begin(), text.end());
}

std::map<std::string, std::string> read_launcher_binds() {
  std::map<std::string, std::string> binds;
  std::string data;
  if (!utils::io::read_file(get_binds_file(), &data))
    return binds;

  std::istringstream stream(data);
  std::string line;
  while (std::getline(stream, line)) {
    utils::string::trim(line);
    if (line.size() < 7 || _strnicmp(line.c_str(), "bind ", 5) != 0)
      continue;
    std::string rest = line.substr(5);
    const size_t separator = rest.find(' ');
    if (separator == std::string::npos)
      continue;
    std::string key = utils::string::to_lower(rest.substr(0, separator));
    std::string command = rest.substr(separator + 1);
    utils::string::trim(key);
    utils::string::trim(command);
    if (command.size() >= 2 && command.front() == '"' && command.back() == '"')
      command = command.substr(1, command.size() - 2);
    if (!key.empty() && !command.empty())
      binds[key] = command;
  }
  return binds;
}

bool valid_bind_key(const std::string &key) {
  if (key.empty() || key.size() > 32)
    return false;
  return std::none_of(key.begin(), key.end(), [](const uint8_t c) {
    return std::isspace(c) || c == '"' || c == ';';
  });
}

bool valid_bind_command(const std::string &command) {
  return !command.empty() && command.size() <= 512 &&
         command.find_first_of("\r\n\"") == std::string::npos;
}

// For a value that's written between quotes on a line of its own
bool valid_config_value(const std::string &value) {
  return value.size() <= 512 &&
         value.find_first_of("\r\n\"") == std::string::npos;
}

bool valid_config_key(const std::string &key) {
  return !key.empty() && key.size() <= 64 &&
         std::all_of(key.begin(), key.end(), [](const uint8_t c) {
           return std::isalnum(c) || c == '_';
         });
}

bool write_launcher_binds(const std::map<std::string, std::string> &binds) {
  std::error_code ec;
  std::filesystem::create_directories(get_binds_file().parent_path(), ec);
  if (ec)
    return false;
  std::string data;
  for (const auto &[key, command] : binds)
    data += "bind " + key + " \"" + command + "\"\n";
  return utils::io::write_file(get_binds_file(), data);
}

std::string launcher_binds_json() {
  rapidjson::StringBuffer buffer;
  rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
  writer.StartArray();
  for (const auto &[key, command] : read_launcher_binds()) {
    writer.StartObject();
    writer.Key("key");
    writer.String(key.c_str());
    writer.Key("command");
    writer.String(command.c_str());
    writer.EndObject();
  }
  writer.EndArray();
  return {buffer.GetString(), buffer.GetSize()};
}

std::mutex library_list_mutex;
std::string library_list_cache;
uint64_t library_list_revision = 0;
bool library_steam_reached = false;
std::atomic<bool> library_list_loading{false};

void set_library_list(std::string json, const bool steam_reached) {
  std::lock_guard lock(library_list_mutex);
  library_list_cache = std::move(json);
  library_steam_reached = steam_reached;
  ++library_list_revision;
}

std::mutex folder_picker_mutex;
std::string folder_picker_result;
std::atomic<bool> folder_picker_busy{false};
std::atomic<bool> folder_picker_done{false};

std::mutex remove_status_mutex;
std::string remove_status_message;
double remove_progress_percent = 0.0;
std::string remove_progress_details;
std::atomic<bool> remove_running{false};

void set_remove_status(const std::string &msg, double pct,
                       const std::string &details = "") {
  std::lock_guard lock(remove_status_mutex);
  remove_status_message = msg;
  remove_progress_percent = pct;
  remove_progress_details = details;
}

void reset_remove_status() {
  std::lock_guard lock(remove_status_mutex);
  remove_status_message.clear();
  remove_progress_percent = 0.0;
  remove_progress_details.clear();
}

std::mutex verify_mutex;
std::string verify_status_message;
double verify_progress_percent = 0.0;
std::string verify_progress_details;
std::vector<std::string> verify_changed_files;
std::atomic<bool> verify_running{false};
std::atomic<bool> verify_cancel_requested{false};

void set_verify_status(const std::string &msg, double pct,
                       const std::string &details) {
  std::lock_guard lock(verify_mutex);
  verify_status_message = msg;
  verify_progress_percent = pct;
  verify_progress_details = details;
}

void reset_verify_status() {
  std::lock_guard lock(verify_mutex);
  verify_status_message.clear();
  verify_progress_percent = 0.0;
  verify_progress_details.clear();
  verify_changed_files.clear();
}

// Empty if the file can't be read or the check was cancelled
std::optional<std::string>
compute_file_xxh3(const std::filesystem::path &file_path) {
  std::ifstream file_stream(file_path, std::ios::binary);
  if (!file_stream.is_open())
    return std::nullopt;

  XXH3_state_t *state = XXH3_createState();
  if (!state)
    return std::nullopt;
  const auto _ = gsl_lite::finally([state] { XXH3_freeState(state); });
  XXH3_64bits_reset(state);

  constexpr std::size_t read_buffer_size = 4ull * 1024ull * 1024ull;
  std::string buffer(read_buffer_size, '\0');
  while (file_stream) {
    if (verify_cancel_requested)
      return std::nullopt;
    file_stream.read(buffer.data(), read_buffer_size);
    XXH3_64bits_update(state, buffer.data(),
                       static_cast<size_t>(file_stream.gcount()));
  }
  if (!file_stream.eof())
    return std::nullopt;

  // Output as uppercase hex in native (little-endian) byte order
  const XXH64_hash_t hash_value = XXH3_64bits_digest(state);
  std::string result;
  for (const uint8_t byte :
       std::bit_cast<std::array<uint8_t, sizeof(hash_value)>>(hash_value)) {
    result += std::format("{:02X}", byte);
  }
  return result;
}

enum class file_state {
  unchecked,
  ok,
  missing,
  wrong_size,
  corrupt,
  unreadable
};

file_state check_game_file(const std::filesystem::path &file,
                           const uint64_t expected_size,
                           const std::string &expected_hash) {
  std::error_code ec;
  if (!std::filesystem::exists(file, ec))
    return file_state::missing;
  if (std::filesystem::file_size(file, ec) != expected_size)
    return file_state::wrong_size;
  if (expected_hash.empty() || expected_size == 0)
    return file_state::ok;
  const std::optional<std::string> hash = compute_file_xxh3(file);
  if (!hash)
    return file_state::unreadable;
  return *hash == expected_hash ? file_state::ok : file_state::corrupt;
}

void verify_game_thread(const std::string &modes_csv) {
  verify_cancel_requested = false;
  set_verify_status("Preparing verification...", 0.0, "");

  try {

    std::vector<std::string> prefixes = utils::string::split(modes_csv, ',');
    for (std::string &p : prefixes)
      utils::string::trim(p);

    if (prefixes.size() == 1 && prefixes[0] == "all") {
      prefixes = {"cp_", "mp_", "zm_"};
    }

    bool want_cp = false, want_mp = false, want_zm = false;
    for (const std::string &p : prefixes) {
      if (p == "cp_")
        want_cp = true;
      else if (p == "mp_")
        want_mp = true;
      else if (p == "zm_")
        want_zm = true;
    }
    bool want_all = want_cp && want_mp && want_zm;

    std::string mode_label;
    if (want_all)
      mode_label = "All";
    else {
      if (want_zm)
        mode_label += "Zombies ";
      if (want_mp)
        mode_label += "Multiplayer ";
      if (want_cp)
        mode_label += "Campaign ";
      utils::string::trim(mode_label);
    }

    char cwd[MAX_PATH];
    GetCurrentDirectoryA(sizeof(cwd), cwd);
    std::filesystem::path base(cwd);

    const std::filesystem::path manifest_path =
        game::get_data_path() / "launcher" / "verification.json";
    if (!std::filesystem::exists(manifest_path)) {
      set_verify_status(
          "verification.json not found in " + manifest_path.string(), 0.0, "");
      verify_running = false;
      return;
    }

    set_verify_status("Loading manifest...", 0.0, "Mode: " + mode_label);
    std::ifstream mf(manifest_path, std::ios::binary);
    std::string manifest_str((std::istreambuf_iterator<char>(mf)),
                             std::istreambuf_iterator<char>());
    mf.close();

    rapidjson::Document manifest;
    if (manifest.Parse(manifest_str.c_str()).HasParseError() ||
        !manifest.IsObject()) {
      set_verify_status("Failed to parse verification.json manifest", 0.0, "");
      verify_running = false;
      return;
    }

    const rapidjson::Document::ConstMemberIterator files_it =
        manifest.FindMember("files");
    if (files_it == manifest.MemberEnd() || !files_it->value.IsArray()) {
      set_verify_status("Invalid manifest: no files array", 0.0, "");
      verify_running = false;
      return;
    }

    auto should_include_component = [&](const std::string &comp) -> bool {
      if (comp == "redist")
        return false; // skip redistributables
      if (comp == "base")
        return true;
      if (comp == "sp")
        return want_cp;
      if (comp == "zc")
        return want_zm;
      if (comp == "dlc")
        return want_mp || want_zm;
      return want_all;
    };

    std::vector<std::string> exclude_prefixes;
    if (!want_cp) {
      exclude_prefixes.push_back("cp_");
      exclude_prefixes.push_back("en_cp_");
    }
    if (!want_mp) {
      exclude_prefixes.push_back("mp_");
      exclude_prefixes.push_back("en_mp_");
    }
    if (!want_zm) {
      exclude_prefixes.push_back("zm_");
      exclude_prefixes.push_back("en_zm_");
    }

    auto should_exclude_file = [&](const std::string &filepath) -> bool {
      if (want_all)
        return false;
      std::string fname = filepath;
      const size_t slash = fname.rfind('/');
      if (slash != std::string::npos)
        fname = fname.substr(slash + 1);
      fname = utils::string::to_lower(fname);
      for (const std::string &ex : exclude_prefixes) {
        if (fname.rfind(ex, 0) == 0)
          return true;
      }
      return false;
    };

    struct manifest_entry {
      std::string path;
      std::uint64_t expected_size;
      std::string expected_hash;
      std::string component;
    };
    std::vector<manifest_entry> files_to_check;

    set_verify_status("Filtering manifest files...", 0.0,
                      "Mode: " + mode_label);

    const rapidjson::Value &files_array = files_it->value;
    for (rapidjson::SizeType i = 0; i < files_array.Size(); i++) {
      const rapidjson::Value &entry = files_array[i];
      if (!entry.IsArray() || entry.Size() < 4)
        continue;
      if (!entry[0].IsString() || !entry[3].IsString())
        continue;

      std::string path = entry[0].GetString();
      std::uint64_t size = 0;
      if (entry[1].IsUint64())
        size = entry[1].GetUint64();
      else if (entry[1].IsInt64())
        size = static_cast<std::uint64_t>(entry[1].GetInt64());
      else if (entry[1].IsUint())
        size = entry[1].GetUint();
      std::string hash_str;
      if (entry.Size() >= 3 && entry[2].IsString())
        hash_str = entry[2].GetString();
      std::string comp = entry[3].GetString();

      if (!should_include_component(comp))
        continue;
      if (should_exclude_file(path))
        continue;

      files_to_check.push_back({path, size, hash_str, comp});
    }

    struct component_stats {
      std::string display_name;
      std::uint32_t total = 0;
      std::uint32_t ok = 0;
      std::uint32_t missing = 0;
      std::uint32_t size_mismatch = 0;
      std::uint32_t hash_mismatch = 0;
      std::vector<std::string> missing_files;
    };
    std::map<std::string, component_stats> comp_stats;

    auto friendly_comp_name = [&](const std::string &key) -> std::string {
      if (key == "base")
        return "Base Game";
      if (key == "sp")
        return "Campaign";
      if (key == "zc")
        return "Zombie Chronicles";
      if (key == "dlc") {
        if (want_mp && !want_zm)
          return "MP DLC";
        if (want_zm && !want_mp)
          return "ZM DLC";
        return "DLC";
      }
      return key;
    };
    const rapidjson::Document::ConstMemberIterator comps_it =
        manifest.FindMember("components");
    if (comps_it != manifest.MemberEnd() && comps_it->value.IsObject()) {
      for (auto it = comps_it->value.MemberBegin();
           it != comps_it->value.MemberEnd(); ++it) {
        std::string key(it->name.GetString(), it->name.GetStringLength());
        comp_stats[key].display_name = friendly_comp_name(key);
      }
    }

    // Read several files at once, as one thread can't keep a fast drive busy
    std::vector<file_state> states(files_to_check.size());
    {
      uint64_t total_bytes = 0;
      for (const manifest_entry &fe : files_to_check)
        total_bytes += fe.expected_size;

      std::atomic<size_t> next_file{0};
      std::atomic<size_t> checked_files{0};
      std::atomic<uint64_t> checked_bytes{0};
      const auto check_files = [&] {
        for (size_t i = next_file++;
             i < files_to_check.size() && !verify_cancel_requested;
             i = next_file++) {
          const manifest_entry &fe = files_to_check[i];
          set_verify_status(
              "Verifying (" + mode_label + ")...",
              total_bytes ? 99.9 * static_cast<double>(checked_bytes.load()) /
                                static_cast<double>(total_bytes)
                          : 0.0,
              fe.path.substr(fe.path.rfind('/') + 1) + " (" +
                  std::to_string(checked_files.load() + 1) + "/" +
                  std::to_string(files_to_check.size()) + ")");
          states[i] = check_game_file(base / fe.path, fe.expected_size,
                                      fe.expected_hash);
          checked_bytes += fe.expected_size;
          ++checked_files;
        }
      };

      std::vector<std::future<void>> workers;
      const uint32_t worker_count =
          std::clamp(std::thread::hardware_concurrency() / 2, 1u, 4u);
      for (uint32_t i = 0; i < worker_count; ++i)
        workers.push_back(std::async(std::launch::async, check_files));
      for (std::future<void> &worker : workers)
        worker.get();
    }

    if (verify_cancel_requested) {
      set_verify_status("Cancelled", 0.0, "");
      verify_running = false;
      return;
    }

    std::uint32_t total = static_cast<std::uint32_t>(files_to_check.size());
    std::uint32_t ok_count = 0;
    std::uint32_t missing_count = 0;
    std::uint32_t size_mismatch_count = 0;
    std::uint32_t hash_mismatch_count = 0;
    std::uint32_t warn_missing_count = 0;
    std::uint32_t warn_size_count = 0;
    std::uint32_t warn_hash_count = 0;
    std::vector<std::string> problematic_files;

    for (std::uint32_t i = 0; i < total; i++) {
      const manifest_entry &fe = files_to_check[i];
      component_stats &cs = comp_stats[fe.component];
      if (cs.display_name.empty())
        cs.display_name = fe.component;
      cs.total++;

      bool is_dlc_or_zc = (fe.component == "dlc" || fe.component == "zc");
      std::string severity = is_dlc_or_zc ? "warning" : "error";

      if (states[i] == file_state::missing) {
        if (is_dlc_or_zc) {
          warn_missing_count++;
        } else {
          missing_count++;
        }
        cs.missing++;
        cs.missing_files.push_back(fe.path);
        problematic_files.push_back("[" + severity + "] " + fe.path +
                                    " (missing - " + cs.display_name + ")");
      } else if (states[i] == file_state::wrong_size) {
        if (is_dlc_or_zc) {
          warn_size_count++;
        } else {
          size_mismatch_count++;
        }
        cs.size_mismatch++;
        problematic_files.push_back("[" + severity + "] " + fe.path +
                                    " (wrong size - " + cs.display_name + ")");
      } else if (states[i] != file_state::ok) {
        if (is_dlc_or_zc) {
          warn_hash_count++;
        } else {
          hash_mismatch_count++;
        }
        cs.hash_mismatch++;
        problematic_files.push_back("[" + severity + "] " + fe.path +
                                    (states[i] == file_state::unreadable
                                         ? " (could not be read - "
                                         : " (corrupt - ") +
                                    cs.display_name + ")");
      } else {
        ok_count++;
        cs.ok++;
      }
    }

    const std::uint32_t error_total =
        missing_count + size_mismatch_count + hash_mismatch_count;
    const std::uint32_t warn_total =
        warn_missing_count + warn_size_count + warn_hash_count;

    std::string result_msg = mode_label + ": Verified " +
                             std::to_string(total) +
                             " files: " + std::to_string(ok_count) + " OK";
    if (error_total > 0) {
      result_msg += " | ERRORS:";
      if (missing_count > 0)
        result_msg += " " + std::to_string(missing_count) + " missing";
      if (size_mismatch_count > 0)
        result_msg += " " + std::to_string(size_mismatch_count) + " wrong size";
      if (hash_mismatch_count > 0)
        result_msg += " " + std::to_string(hash_mismatch_count) + " corrupt";
    }
    if (warn_total > 0) {
      result_msg += " | Optional (DLC):";
      if (warn_missing_count > 0)
        result_msg += " " + std::to_string(warn_missing_count) + " missing";
      if (warn_size_count > 0)
        result_msg += " " + std::to_string(warn_size_count) + " wrong size";
      if (warn_hash_count > 0)
        result_msg += " " + std::to_string(warn_hash_count) + " corrupt";
    }
    if (error_total == 0 && warn_total == 0)
      result_msg += " - all good!";

    std::vector<std::string> comp_issues;
    for (const auto &[comp_key, cs] : comp_stats) {
      if (cs.missing > 0 || cs.size_mismatch > 0 || cs.hash_mismatch > 0) {
        std::string issue = cs.display_name + ": ";
        std::vector<std::string> parts;
        if (cs.missing > 0)
          parts.push_back(std::to_string(cs.missing) + " missing");
        if (cs.size_mismatch > 0)
          parts.push_back(std::to_string(cs.size_mismatch) + " wrong size");
        if (cs.hash_mismatch > 0)
          parts.push_back(std::to_string(cs.hash_mismatch) + " corrupt");
        for (size_t j = 0; j < parts.size(); j++) {
          if (j > 0)
            issue += ", ";
          issue += parts[j];
        }
        comp_issues.push_back(issue);
      }
    }
    if (!comp_issues.empty()) {
      result_msg += " | ";
      for (size_t i = 0; i < comp_issues.size(); i++) {
        if (i > 0)
          result_msg += " ; ";
        result_msg += comp_issues[i];
      }
    }

    {
      std::lock_guard lock(verify_mutex);
      verify_changed_files = std::move(problematic_files);
    }
    set_verify_status(result_msg, 100.0, "Done");

  } catch (...) {
    set_verify_status("Verification failed (try again)", 0.0, "");
  }
  verify_running = false;
}

void workshop_remove_one(const std::string &folder_name) {
  std::string trimmed = folder_name;
  utils::string::trim(trimmed);
  const std::filesystem::path name = path_from_utf8(trimmed).filename();
  // ".." would be the whole game folder
  if (name.empty() || name == "." || name == "..")
    return;

  std::error_code ec;
  std::filesystem::remove_all(game::get_game_path() / "mods" / name, ec);
  std::filesystem::remove_all(game::get_game_path() / "usermaps" / name, ec);
  launcher::workshop::try_refresh_workshop_content();
}

bool is_safe_workshop_item_path(const std::filesystem::path &target) {
  if (!target.is_absolute())
    return false;

  std::error_code ec;
  const std::filesystem::path normalized_target =
      std::filesystem::weakly_canonical(target, ec);
  if (ec)
    return false;

  std::vector<std::filesystem::path> roots = {
      game::get_game_path() / "mods", game::get_game_path() / "usermaps",
      ::workshop::server_downloads_folder(game::ZoneType::MOD),
      ::workshop::server_downloads_folder(game::ZoneType::USERMAP)};
  const std::filesystem::path &steam_workshop = get_steam_workshop_path();
  if (!steam_workshop.empty())
    roots.push_back(steam_workshop);

  const auto lower_path = [](const std::filesystem::path &path) {
    std::wstring value = path.wstring();
    std::ranges::transform(
        value.begin(), value.end(), value.begin(),
        [](const wchar_t c) { return static_cast<wchar_t>(::towlower(c)); });
    return value;
  };

  const std::wstring target_value = lower_path(normalized_target);
  for (const std::filesystem::path &root : roots) {
    ec.clear();
    const std::filesystem::path normalized_root =
        std::filesystem::weakly_canonical(root, ec);
    if (ec)
      continue;
    std::wstring root_value = lower_path(normalized_root);
    if (!root_value.empty() && root_value.back() != L'\\' &&
        root_value.back() != L'/')
      root_value.push_back(L'\\');
    if (target_value.starts_with(root_value))
      return true;
  }
  return false;
}

} // namespace

bool workshop_remove_by_path(const std::filesystem::path &target,
                             std::string &error) {
  if (target.empty()) {
    error = "The installation path is empty.";
    return false;
  }
  if (!is_safe_workshop_item_path(target)) {
    error = "The installation path is outside the allowed Workshop folders.";
    return false;
  }
  std::error_code ec;
  if (!std::filesystem::exists(target, ec)) {
    if (ec) {
      error = ec.message();
      return false;
    }
    launcher::workshop::try_refresh_workshop_content();
    return true;
  }
  if (!std::filesystem::is_directory(target, ec) || ec) {
    error = ec ? ec.message() : "The installation path is not a folder.";
    return false;
  }
  std::filesystem::remove_all(target, ec);
  if (ec) {
    error = ec.message();
    return false;
  }
  if (std::filesystem::exists(target, ec)) {
    error = ec ? ec.message() : "The folder still exists after removal.";
    return false;
  }
  launcher::workshop::try_refresh_workshop_content();
  return true;
}

namespace {
constexpr std::string_view IMAGE_EXTENSIONS[] = {".jpg",  ".jpeg", ".png",
                                                 ".webp", ".gif",  ".bmp"};

bool path_starts_with_ignore_case(const std::string &stem,
                                  const std::string &prefix) {
  if (prefix.size() > stem.size())
    return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (std::tolower(static_cast<uint8_t>(stem[i])) !=
        std::tolower(static_cast<uint8_t>(prefix[i])))
      return false;
  }
  return true;
}

bool has_image_extension(const std::filesystem::path &p) {
  const std::string ext = utils::string::to_lower(path_to_utf8(p.extension()));
  for (const std::string_view &e : IMAGE_EXTENSIONS)
    if (ext == e)
      return true;
  return false;
}

std::filesystem::path
find_mod_image_path(const std::filesystem::path &mod_root) {
  std::filesystem::path zone_dir = mod_root / "zone";
  std::vector<std::filesystem::path> dirs_to_scan = {mod_root};
  if (std::filesystem::exists(zone_dir))
    dirs_to_scan.push_back(zone_dir);

  std::filesystem::path found_preview, found_loading, found_any;
  for (const std::filesystem::path &dir : dirs_to_scan) {
    std::error_code ec;
    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(dir, ec)) {
      if (!entry.is_regular_file(ec))
        continue;
      const std::u8string stem = entry.path().stem().u8string();
      const std::string stem_lower =
          utils::string::to_lower(std::string(stem.begin(), stem.end()));
      if (!has_image_extension(entry.path()))
        continue;
      std::filesystem::path abs_path =
          std::filesystem::absolute(entry.path(), ec);
      if (path_starts_with_ignore_case(stem_lower, "previewimage")) {
        if (found_preview.empty())
          found_preview = std::move(abs_path);
      } else if (path_starts_with_ignore_case(stem_lower, "loadingimage")) {
        if (found_loading.empty())
          found_loading = std::move(abs_path);
      } else if (found_any.empty())
        found_any = std::move(abs_path);
    }
  }
  if (!found_preview.empty())
    return found_preview;
  if (!found_loading.empty())
    return found_loading;
  return found_any;
}

// Encodes as UTF-8 and percent-escapes everything else, so user folders with
// accents, other scripts, spaces or '#' still resolve
std::string path_to_file_url(const std::filesystem::path &path) {
  if (path.empty())
    return {};
  std::string url = "file:///";
  for (const char8_t chr : path.generic_u8string()) {
    const unsigned char byte = static_cast<unsigned char>(chr);
    if ((byte < 0x80 && std::isalnum(byte)) || std::strchr("-._~/:", byte)) {
      url.push_back(static_cast<char>(byte));
    } else {
      url += std::format("%{:02X}", byte);
    }
  }
  return url;
}

bool is_web_url(const std::string &url) {
  const std::string lower = utils::string::to_lower(url);
  return (lower.starts_with("https://") || lower.starts_with("http://")) &&
         std::ranges::none_of(url, [](const unsigned char c) {
           return c <= ' ' || c == '"' || c == '\\' || c == 0x7F;
         });
}

struct mode_info {
  const char *prefix;
  const char *key;
  std::uint64_t total_size = 0;
  std::uint32_t file_count = 0;
};
constexpr std::string_view SCAN_DIRECTORIES[] = {"zone", "video"};
std::string get_mode_files_info() {
  char cwd[MAX_PATH];
  GetCurrentDirectoryA(sizeof(cwd), cwd);
  std::filesystem::path base(cwd);

  mode_info modes[] = {{"cp_", "campaign", 0, 0},
                       {"mp_", "multiplayer", 0, 0},
                       {"zm_", "zombies", 0, 0}};
  for (const std::string_view &dir_name : SCAN_DIRECTORIES) {
    std::filesystem::path dir = base / dir_name;
    if (!std::filesystem::exists(dir))
      continue;

    std::error_code ec;
    for (const std::filesystem::directory_entry &entry :
         std::filesystem::recursive_directory_iterator(dir, ec)) {
      if (!entry.is_regular_file(ec))
        continue;
      const std::string filename =
          utils::string::to_lower(path_to_utf8(entry.path().filename()));

      for (mode_info &m : modes) {
        if (filename.rfind(m.prefix, 0) == 0) {
          m.total_size += entry.file_size(ec);
          m.file_count++;
          break;
        }
      }
    }
  }

  rapidjson::StringBuffer buf;
  rapidjson::Writer<rapidjson::StringBuffer> w(buf);
  w.StartObject();
  for (const mode_info &m : modes) {
    w.Key(m.key);
    w.StartObject();
    w.Key("count");
    w.Uint(m.file_count);
    w.Key("size");
    w.Uint64(m.total_size);
    w.Key("sizeHuman");
    w.String(::workshop::human_readable_size(m.total_size).c_str());
    w.EndObject();
  }
  w.EndObject();
  return std::string(buf.GetString(), buf.GetSize());
}

std::string remove_mode_files(const std::string &prefixes_csv) {
  char cwd[MAX_PATH];
  GetCurrentDirectoryA(sizeof(cwd), cwd);
  std::filesystem::path base(cwd);

  std::vector<std::string> prefixes = utils::string::split(prefixes_csv, ',');
  for (std::string &p : prefixes)
    utils::string::trim(p);
  std::vector<std::filesystem::path> to_delete;
  for (const std::string_view &dir_name : SCAN_DIRECTORIES) {
    std::filesystem::path dir = base / dir_name;
    if (!std::filesystem::exists(dir))
      continue;

    std::error_code ec;
    for (const std::filesystem::directory_entry &entry :
         std::filesystem::recursive_directory_iterator(dir, ec)) {
      if (!entry.is_regular_file(ec))
        continue;
      const std::string filename =
          utils::string::to_lower(path_to_utf8(entry.path().filename()));

      for (const std::string &prefix : prefixes) {
        if (!prefix.empty() && filename.rfind(prefix, 0) == 0) {
          to_delete.push_back(entry.path());
          break;
        }
      }
    }
  }

  std::uint64_t removed_size = 0;
  std::uint32_t removed_count = 0;
  std::uint32_t failed_count = 0;

  for (const std::filesystem::path &file : to_delete) {
    std::error_code ec;
    uintmax_t fsize = std::filesystem::file_size(file, ec);
    if (std::filesystem::remove(file, ec)) {
      removed_size += fsize;
      removed_count++;
    } else {
      failed_count++;
    }
  }

  rapidjson::StringBuffer buf;
  rapidjson::Writer<rapidjson::StringBuffer> w(buf);
  w.StartObject();
  w.Key("removedCount");
  w.Uint(removed_count);
  w.Key("removedSize");
  w.String(::workshop::human_readable_size(removed_size).c_str());
  w.Key("failedCount");
  w.Uint(failed_count);
  w.EndObject();
  return std::string(buf.GetString(), buf.GetSize());
}

const std::filesystem::path &get_steam_workshop_path() {
  static const std::filesystem::path result = []() {
    const std::filesystem::path &base = game::get_game_path();

    const std::filesystem::path steamapps = base.parent_path().parent_path();
    const std::filesystem::path workshop_path =
        steamapps / "workshop" / "content" / game::APP_ID_STR;
    return std::filesystem::exists(workshop_path) ? workshop_path
                                                  : std::filesystem::path();
  }();
  return result;
}

struct folder_stats {
  uint64_t size = 0;
  uint64_t newest_write = 0;
};

// Listing a folder already gives the size and date of every file in it, so
// this doesn't have to open any of them
folder_stats measure_folder(const std::filesystem::path &folder) {
  folder_stats stats;
  std::error_code ec;
  constexpr auto options =
      std::filesystem::directory_options::skip_permission_denied |
      std::filesystem::directory_options::follow_directory_symlink;
  for (std::filesystem::recursive_directory_iterator it(folder, options, ec),
       end;
       !ec && it != end; it.increment(ec)) {
    std::error_code file_error;
    if (!it->is_regular_file(file_error))
      continue;
    const uint64_t size = it->file_size(file_error);
    if (!file_error)
      stats.size += size;
    const std::filesystem::file_time_type time =
        it->last_write_time(file_error);
    if (!file_error) {
      stats.newest_write = std::max<uint64_t>(
          stats.newest_write,
          std::chrono::system_clock::to_time_t(
              std::chrono::clock_cast<std::chrono::system_clock>(time)));
    }
  }
  return stats;
}

struct mod_item_info {
  std::string name;
  std::string folder;
  std::string type;
  std::string id;
  std::string image;
  std::string source;
  std::string path;
  std::string description;
  std::filesystem::path dir_path;
};

bool folder_has_zone_content(const std::filesystem::path &dir) {
  std::error_code ec;
  const std::filesystem::path zone_dir = dir / "zone";
  if (std::filesystem::exists(zone_dir, ec)) {
    for (const std::filesystem::directory_entry &f :
         std::filesystem::directory_iterator(zone_dir, ec)) {
      if (f.is_regular_file(ec) && f.path().extension() == ".ff")
        return true;
    }
  }
  for (const std::filesystem::directory_entry &f :
       std::filesystem::directory_iterator(dir, ec)) {
    if (f.is_regular_file(ec) && f.path().extension() == ".ff")
      return true;
  }
  return false;
}

bool try_parse_workshop_json(const std::filesystem::path &dir,
                             mod_item_info &item) {
  std::filesystem::path zone_json = dir / "zone" / "workshop.json";
  std::string data;
  if (!utils::io::read_file(zone_json, &data))
    return false;
  rapidjson::Document doc;
  if (doc.Parse(data.c_str()).HasParseError() || !doc.IsObject())
    return false;
  if (!doc.HasMember("Title") || !doc["Title"].IsString() ||
      !doc.HasMember("FolderName"))
    return false;
  item.name = doc["Title"].GetString();
  if (doc.HasMember("Type") && doc["Type"].IsString()) {
    item.type = utils::string::to_lower(doc["Type"].GetString()) == "map"
                    ? "map"
                    : "mod";
  }
  if (doc.HasMember("Description") && doc["Description"].IsString()) {
    item.description = doc["Description"].GetString();
    if (item.description.size() > 300)
      item.description = item.description.substr(0, 300) + "...";
  }
  if (doc.HasMember("PublisherID")) {
    const rapidjson::Value &pid = doc["PublisherID"];
    if (pid.IsString())
      item.id = pid.GetString();
    else if (pid.IsInt64())
      item.id = std::to_string(pid.GetInt64());
    else if (pid.IsUint64())
      item.id = std::to_string(pid.GetUint64());
  }
  return true;
}

std::vector<mod_item_info> find_workshop_items() {
  const std::filesystem::path &base = game::get_game_path();

  std::vector<mod_item_info> items;
  std::set<std::filesystem::path> seen_paths;

  const auto read_item = [&](const std::filesystem::path &dir, const char *type,
                             const std::string_view source) {
    std::error_code ec;
    if (!seen_paths.insert(std::filesystem::absolute(dir, ec)).second) {
      return true;
    }
    mod_item_info item;
    item.folder = path_to_utf8(dir.filename());
    item.type = type;
    item.dir_path = dir;
    item.path = path_to_utf8(dir);
    item.source = source;
    if (!try_parse_workshop_json(dir, item)) {
      if (!folder_has_zone_content(dir)) {
        return false;
      }
      item.name = item.folder;
      if (utils::string::is_numeric(item.folder)) {
        item.id = item.folder;
      }
    }
    const std::filesystem::path image_path = find_mod_image_path(dir);
    if (!image_path.empty()) {
      item.image = path_to_file_url(image_path);
    }
    items.push_back(std::move(item));
    return true;
  };

  // One unusual folder shouldn't hide all the others
  const auto add_item = [&](const std::filesystem::path &dir, const char *type,
                            const std::string_view source) {
    try {
      return read_item(dir, type, source);
    } catch (const std::exception &e) {
      printf("Skipping a Workshop folder: %s\n", e.what());
      return true;
    }
  };

  const auto scan = [&](const std::filesystem::path &parent, const char *type,
                        const std::string_view source = {}) {
    const bool from_steam = source == "steam";
    std::error_code ec;
    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(parent, ec)) {
      if (!entry.is_directory(ec) || add_item(entry.path(), type, source) ||
          !from_steam) {
        continue;
      }
      for (const std::filesystem::directory_entry &child :
           std::filesystem::directory_iterator(entry.path(), ec)) {
        if (child.is_directory(ec)) {
          add_item(child.path(), type, source);
        }
      }
    }
  };

  scan(base / "usermaps", "map");
  scan(base / "mods", "mod");
  const std::filesystem::path &steam_ws = get_steam_workshop_path();
  if (!steam_ws.empty()) {
    scan(steam_ws, "mod", "steam");
  }
  for (const auto &[type, name] : {std::pair{game::ZoneType::USERMAP, "map"},
                                   std::pair{game::ZoneType::MOD, "mod"}}) {
    scan(::workshop::server_downloads_folder(type), name, "server");
  }

  return items;
}

using folder_stats_map = std::map<std::filesystem::path, folder_stats>;
using workshop_meta_map = std::map<std::string, workshop::workshop_item_meta>;

std::string workshop_list_json(const std::vector<mod_item_info> &items,
                               const folder_stats_map &folders,
                               const workshop_meta_map &meta_map) {
  rapidjson::StringBuffer buf;
  rapidjson::Writer<rapidjson::StringBuffer> w(buf);
  w.StartArray();
  for (const mod_item_info &it : items) {
    w.StartObject();
    w.Key("name");
    w.String(it.name.c_str());
    w.Key("folder");
    w.String(it.folder.c_str());
    w.Key("type");
    w.String(it.type.c_str());
    w.Key("id");
    w.String(it.id.c_str());
    if (!it.image.empty()) {
      w.Key("image");
      w.String(it.image.c_str());
    }
    if (!it.source.empty()) {
      w.Key("source");
      w.String(it.source.c_str());
    }
    w.Key("path");
    w.String(it.path.c_str());

    const auto folder = folders.find(it.dir_path);
    const folder_stats stats =
        folder == folders.end() ? folder_stats{} : folder->second;
    w.Key("localSize");
    w.Uint64(stats.size);
    if (!it.description.empty()) {
      w.Key("description");
      w.String(it.description.c_str());
    }

    if (!it.id.empty()) {
      const auto mi = meta_map.find(it.id);
      if (mi != meta_map.end()) {
        const workshop::workshop_item_meta &m = mi->second;
        // Joining the server is what updates its copy
        if (it.source != "server" && stats.newest_write > 0 &&
            m.time_updated > stats.newest_write) {
          w.Key("needsUpdate");
          w.Bool(true);
        }
        if (m.file_size > 0) {
          w.Key("file_size");
          w.Uint64(m.file_size);
        }
        if (m.subs > 0) {
          w.Key("subs");
          w.Int64(m.subs);
        }
        if (m.favorites > 0) {
          w.Key("favorites");
          w.Int64(m.favorites);
        }
        if (m.star_rating > 0) {
          w.Key("starRating");
          w.Int(m.star_rating);
        }
        if (!m.description.empty() && it.description.empty()) {
          w.Key("description");
          w.String(m.description.c_str());
        }
        if (it.image.empty() && !m.preview_url.empty()) {
          w.Key("image");
          w.String(m.preview_url.c_str());
        }
      }
    }
    w.EndObject();
  }
  w.EndArray();
  return std::string(buf.GetString(), buf.GetSize());
}

// Lists the items straight away with what is known about them, then adds their
// sizes and what Steam says about them
void refresh_library_list() {
  static folder_stats_map folders;
  static workshop_meta_map meta;

  const std::vector<mod_item_info> items = find_workshop_items();
  set_library_list(workshop_list_json(items, folders, meta), false);

  std::vector<std::string> ids;
  for (const mod_item_info &item : items) {
    if (!item.id.empty())
      ids.push_back(item.id);
  }
  std::future<workshop_meta_map> steam = std::async(std::launch::async, [&ids] {
    return workshop::batch_get_workshop_meta(ids);
  });

  folder_stats_map measured;
  for (const mod_item_info &item : items)
    measured[item.dir_path] = measure_folder(item.dir_path);
  folders = std::move(measured);
  set_library_list(workshop_list_json(items, folders, meta), false);

  workshop_meta_map current = steam.get();
  const bool steam_reached = ids.empty() || !current.empty();
  current.merge(meta);
  meta = std::move(current);
  set_library_list(workshop_list_json(items, folders, meta), steam_reached);
}

CComVariant start_removal(std::function<void()> work) {
  if (remove_running.exchange(true))
    return CComVariant("already_running");
  std::thread([work = std::move(work)] {
    try {
      work();
    } catch (const std::exception &e) {
      set_remove_status("Removal failed", 0.0, e.what());
    }
    set_library_list({}, false);
    // Long enough for the page to see how it ended
    std::this_thread::sleep_for(std::chrono::milliseconds(800));
    reset_remove_status();
    remove_running = false;
  }).detach();
  return CComVariant("started");
}

CComVariant start_removing_item(const std::string &folder) {
  return start_removal([folder] {
    set_remove_status("Removing mod...", -1.0, folder);
    workshop_remove_one(folder);
    set_remove_status("Removal complete", 100.0);
  });
}

CComVariant start_removing_path(const std::string &path) {
  return start_removal([path] {
    set_remove_status("Removing mod...", -1.0, path);
    std::string error;
    if (workshop_remove_by_path(path_from_utf8(path), error))
      set_remove_status("Removal complete", 100.0);
    else
      set_remove_status("Removal failed", 0.0, error);
  });
}

void remove_all_items() {
  set_remove_status("Preparing removal...", -1.0);

  std::vector<std::filesystem::path> parents = {
      game::get_game_path() / "mods", game::get_game_path() / "usermaps",
      ::workshop::server_downloads_folder(game::ZoneType::MOD),
      ::workshop::server_downloads_folder(game::ZoneType::USERMAP)};
  if (!get_steam_workshop_path().empty())
    parents.push_back(get_steam_workshop_path());

  std::vector<std::filesystem::path> folders;
  for (const std::filesystem::path &parent : parents) {
    std::error_code ec;
    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(parent, ec)) {
      if (entry.is_directory(ec))
        folders.push_back(entry.path());
    }
  }
  if (folders.empty()) {
    set_remove_status("Nothing to remove", 100.0);
    return;
  }

  size_t failed = 0;
  for (size_t i = 0; i < folders.size(); ++i) {
    set_remove_status(
        "Removing mods...",
        100.0 * static_cast<double>(i) / static_cast<double>(folders.size()),
        path_to_utf8(folders[i].filename()) + "  (" + std::to_string(i + 1) +
            "/" + std::to_string(folders.size()) + ")");
    std::error_code ec;
    std::filesystem::remove_all(folders[i], ec);
    if (ec)
      ++failed;
  }
  launcher::workshop::try_refresh_workshop_content();

  if (failed) {
    set_remove_status("Removal failed", 0.0,
                      std::to_string(failed) + " of " +
                          std::to_string(folders.size()) +
                          " items could not be removed completely.");
  } else {
    set_remove_status("Removal complete", 100.0,
                      std::to_string(folders.size()) + " item" +
                          (folders.size() != 1 ? "s" : "") + " removed");
  }
}

std::string normalize_option_token(std::string token) {
  utils::string::trim(token);

  if (token.empty()) {
    return {};
  }

  while (!token.empty() && token.front() == '-') {
    token.erase(token.begin());
  }

  token = utils::string::to_lower(std::move(token));

  if (token == "safe-mode") {
    token = "safe";
  }
  return token;
}

bool has_launch_option(const std::vector<std::string> &options,
                       const std::string_view wanted) {
  return std::ranges::any_of(options, [wanted](const std::string &option) {
    return normalize_option_token(option) == wanted;
  });
}

bool relaunch_with_launch_options(const std::vector<std::string> &options) {
  const utils::nt::library self =
      utils::nt::library::get_by_address(relaunch_with_launch_options);
  const std::string exe_path = self.get_path().generic_string();

  STARTUPINFOA startup_info;
  PROCESS_INFORMATION process_info;
  ZeroMemory(&startup_info, sizeof(startup_info));
  ZeroMemory(&process_info, sizeof(process_info));
  startup_info.cb = sizeof(startup_info);
  char console_title[] = BRAND_NAME " V" SHORTVERSION;
  startup_info.lpTitle = console_title;

  char current_dir[MAX_PATH];
  GetCurrentDirectoryA(sizeof(current_dir), current_dir);

  std::string command_line = "\"" + exe_path + "\"";

  int num_args = 0;
  LPWSTR *const argv = CommandLineToArgvW(GetCommandLineW(), &num_args);
  if (argv) {
    for (int i = 1; i < num_args; ++i) {
      std::wstring wide_arg(argv[i]);
      std::string arg = utils::string::convert(wide_arg);

      const std::string lower = utils::string::to_lower(arg);
      if (lower == "norelaunch" || lower == "update") {
        continue;
      }

      command_line += " \"" + arg + "\"";
    }

    LocalFree(argv);
  }

  command_line += " \"-launch\"";
  for (const std::string &raw : options) {
    std::string token = normalize_option_token(raw);
    if (token.empty()) {
      continue;
    }

    command_line += " \"-" + token + "\"";
  }

  const DWORD creation_flags =
      has_launch_option(options, "noconsole") ? 0 : CREATE_NEW_CONSOLE;
  if (CreateProcessA(exe_path.data(), command_line.data(), nullptr, nullptr,
                     false, creation_flags, nullptr, current_dir, &startup_info,
                     &process_info)) {
    if (process_info.hThread && process_info.hThread != INVALID_HANDLE_VALUE) {
      CloseHandle(process_info.hThread);
    }

    if (process_info.hProcess &&
        process_info.hProcess != INVALID_HANDLE_VALUE) {
      CloseHandle(process_info.hProcess);
    }

    return true;
  }

  return false;
}

std::filesystem::path profile_path() {
  return game::get_game_path() / "boiii_players";
}

std::filesystem::path backups_path() {
  return game::get_appdata_path() / "backups";
}

std::filesystem::path crash_reports_path() {
  return game::get_appdata_path() / "minidumps";
}

std::string timestamp_for_file() {
  const std::time_t now = std::time(nullptr);
  std::tm local{};
  localtime_s(&local, &now);
  char buffer[32]{};
  std::strftime(buffer, sizeof(buffer), "%Y%m%d-%H%M%S", &local);
  return buffer;
}

std::string strip_color_codes(const std::string &text) {
  std::string result;
  for (size_t i = 0; i < text.size(); ++i) {
    if (text[i] == '^' && i + 1 < text.size() &&
        std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
      ++i;
      continue;
    }
    result += text[i];
  }
  return result;
}

// Zips boiii_players into the backups folder. Returns the backup's path, or
// an empty path if there was nothing to back up or the zip couldn't be written.
std::filesystem::path back_up_profile(const std::string &suffix = {}) {
  const std::filesystem::path profile = profile_path();
  std::error_code ec;
  if (!std::filesystem::is_directory(profile, ec))
    return {};

  utils::compression::zip::archive archive;
  size_t files = 0;
  for (const std::filesystem::directory_entry &entry :
       std::filesystem::recursive_directory_iterator(profile, ec)) {
    if (!entry.is_regular_file(ec))
      continue;
    std::string data;
    if (!utils::io::read_file(entry.path().string(), &data))
      continue;
    archive.add(
        std::filesystem::relative(entry.path(), profile, ec).generic_string(),
        std::move(data));
    ++files;
  }
  if (!files)
    return {};

  std::filesystem::create_directories(backups_path(), ec);
  const std::filesystem::path file =
      backups_path() / ("profile-" + timestamp_for_file() + suffix + ".zip");
  return archive.write(file.string()) ? file : std::filesystem::path{};
}

// Replaces boiii_players with the contents of a backup. Extracts to a
// temporary folder first so a broken backup leaves the profile untouched.
bool restore_profile(const std::filesystem::path &backup) {
  std::string data;
  if (!utils::io::read_file(backup.string(), &data))
    return false;
  const std::unordered_map<std::string, std::vector<uint8_t>> files =
      utils::compression::zip::extract(data);
  if (files.empty())
    return false;

  const std::filesystem::path profile = profile_path();
  const std::filesystem::path staging =
      profile.parent_path() / "boiii_players.restore";
  std::error_code ec;
  std::filesystem::remove_all(staging, ec);
  for (const auto &[name, contents] : files) {
    const std::filesystem::path relative =
        std::filesystem::path(name).lexically_normal();
    // Reject entries that would land outside the profile folder. "\name" has
    // no drive but still starts at the root of one.
    if (relative.empty() || relative.is_absolute() ||
        relative.has_root_name() || relative.has_root_directory() ||
        name.find(':') != std::string::npos ||
        std::any_of(
            relative.begin(), relative.end(),
            [](const std::filesystem::path &part) { return part == ".."; })) {
      std::filesystem::remove_all(staging, ec);
      return false;
    }
    const std::filesystem::path target = staging / relative;
    const std::filesystem::path inside =
        target.lexically_normal().lexically_relative(staging);
    if (inside.empty() || *inside.begin() == "..") {
      std::filesystem::remove_all(staging, ec);
      return false;
    }
    std::filesystem::create_directories(target.parent_path(), ec);
    if (!utils::io::write_file(
            target.string(),
            std::string(reinterpret_cast<const char *>(contents.data()),
                        contents.size()))) {
      std::filesystem::remove_all(staging, ec);
      return false;
    }
  }

  // Keep the current profile until the new one is in place
  std::filesystem::path previous = profile;
  previous += ".previous";
  std::filesystem::remove_all(previous, ec);
  const bool had_profile = std::filesystem::exists(profile, ec);
  if (had_profile) {
    std::filesystem::rename(profile, previous, ec);
    if (ec) {
      std::error_code ignored;
      std::filesystem::remove_all(staging, ignored);
      return false;
    }
  }
  std::filesystem::rename(staging, profile, ec);
  if (ec) {
    std::error_code ignored;
    if (had_profile)
      std::filesystem::rename(previous, profile, ignored);
    std::filesystem::remove_all(staging, ignored);
    return false;
  }
  std::filesystem::remove_all(previous, ec);
  return true;
}
} // namespace

constexpr const char *STEAM_WORKSHOP_API =
    "https://api.steampowered.com/ISteamRemoteStorage/GetPublishedFileDetails/"
    "v1/";
constexpr int BO3_APP_ID = 311210;

std::string get_steam_workshop_preview_url(const std::string &workshop_id) {
  if (workshop_id.empty())
    return {};
  try {
    std::string body = "itemcount=1&publishedfileids[0]=" + workshop_id;
    std::optional<std::string> resp =
        utils::http::post_data(STEAM_WORKSHOP_API, body, 3);
    if (!resp || resp->empty())
      return {};

    rapidjson::Document doc;
    if (doc.Parse(resp->c_str()).HasParseError() || !doc.IsObject())
      return {};
    const rapidjson::Document::ConstMemberIterator resp_it =
        doc.FindMember("response");
    if (resp_it == doc.MemberEnd() || !resp_it->value.IsObject())
      return {};
    const rapidjson::Document::ConstMemberIterator details_it =
        resp_it->value.FindMember("publishedfiledetails");
    if (details_it == resp_it->value.MemberEnd() ||
        !details_it->value.IsArray() || details_it->value.Empty())
      return {};

    const rapidjson::Value &first = details_it->value[0];
    if (!first.IsObject())
      return {};
    const rapidjson::Value::ConstMemberIterator consumer_it =
        first.FindMember("consumer_app_id");
    if (consumer_it == first.MemberEnd())
      return {};
    int app_id = 0;
    if (consumer_it->value.IsInt())
      app_id = consumer_it->value.GetInt();
    else if (consumer_it->value.IsInt64())
      app_id = static_cast<int>(consumer_it->value.GetInt64());
    else if (consumer_it->value.IsString())
      app_id = std::atoi(consumer_it->value.GetString());
    if (app_id != BO3_APP_ID)
      return {};

    const rapidjson::Value::ConstMemberIterator preview_it =
        first.FindMember("preview_url");
    if (preview_it == first.MemberEnd() || !preview_it->value.IsString())
      return {};
    return std::string(preview_it->value.GetString(),
                       preview_it->value.GetStringLength());
  } catch (...) {
    return {};
  }
}

bool is_game_process_running() {
  const DWORD self_pid = GetCurrentProcessId();
  // The game runs inside this program, whatever its file is called
  wchar_t own_path[MAX_PATH]{};
  GetModuleFileNameW(nullptr, own_path, MAX_PATH);
  const std::wstring own_name =
      std::filesystem::path(own_path).filename().wstring();
  const HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snap == INVALID_HANDLE_VALUE)
    return false;

  PROCESSENTRY32W pe{};
  pe.dwSize = sizeof(pe);

  if (Process32FirstW(snap, &pe)) {
    do {
      if (pe.th32ProcessID == self_pid)
        continue;

      std::wstring name(pe.szExeFile);

      if (_wcsicmp(name.c_str(), L"BlackOps3.exe") == 0 ||
          _wcsicmp(name.c_str(), L"boiii.exe") == 0 ||
          _wcsicmp(name.c_str(), own_name.c_str()) == 0) {
        CloseHandle(snap);
        return true;
      }
    } while (Process32NextW(snap, &pe));
  }

  CloseHandle(snap);
  return false;
}

bool run() {
  // Use shared pointers for results to avoid capture-by-reference crashes on
  // exit
  std::shared_ptr<bool> run_game = std::make_shared<bool>(false);
  std::shared_ptr<std::vector<std::string>> launch_options =
      std::make_shared<std::vector<std::string>>();
  {
    html_window window(BRAND_NAME, 1260, 680);

    window.get_html_frame()->register_callback(
        "getVersion",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          return CComVariant(SHORTVERSION);
        });

    window.get_html_frame()->register_callback(
        "openUrl", [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty())
            return {};

          const html_argument &param = params[0];
          if (!param.is_string())
            return {};

          // Windows opens programs and files the same way, and these addresses
          // can come from a Workshop description
          const std::string url = param.get_string();
          if (!is_web_url(url))
            return {};

          ShellExecuteA(nullptr, "open", url.data(), nullptr, nullptr,
                        SW_SHOWNORMAL);

          return {};
        });

    window.get_html_frame()->register_callback(
        "openFolder",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return {};

          // Explorer is named here so that the path can only ever be shown as a
          // folder. Network paths are refused, as opening one signs in to that
          // computer.
          const std::string path = params[0].get_string();
          const std::filesystem::path folder(
              std::u8string(path.begin(), path.end()));
          std::error_code ec;
          const bool on_drive = folder.root_name().native().size() == 2;
          if (!folder.is_absolute() || !on_drive ||
              !std::filesystem::is_directory(folder, ec))
            return {};

          ShellExecuteW(nullptr, L"explore", folder.c_str(), nullptr, nullptr,
                        SW_SHOWNORMAL);

          return {};
        });

    window.get_html_frame()->register_callback(
        "getGamePath",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          char cwd[MAX_PATH];
          GetCurrentDirectoryA(sizeof(cwd), cwd);
          return CComVariant(cwd);
        });

    window.get_html_frame()->register_callback(
        "openFolderPicker",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          if (folder_picker_busy.exchange(true)) {
            return CComVariant("busy");
          }
          folder_picker_done = false;
          {
            std::lock_guard lock(folder_picker_mutex);
            folder_picker_result.clear();
          }

          std::thread([]() {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            std::string selected;
            try {
              IFileOpenDialog *pfd = nullptr;
              HRESULT hr =
                  CoCreateInstance(CLSID_FileOpenDialog, nullptr,
                                   CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd));
              if (SUCCEEDED(hr) && pfd) {
                DWORD opts = 0;
                pfd->GetOptions(&opts);
                pfd->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
                pfd->SetTitle(L"Select your Black Ops 3 installation folder");

                hr = pfd->Show(nullptr);
                if (SUCCEEDED(hr)) {
                  IShellItem *psi = nullptr;
                  if (SUCCEEDED(pfd->GetResult(&psi))) {
                    LPWSTR path_buf = nullptr;
                    if (SUCCEEDED(psi->GetDisplayName(SIGDN_FILESYSPATH,
                                                      &path_buf)) &&
                        path_buf) {
                      const std::wstring wp(path_buf);
                      const int len =
                          WideCharToMultiByte(CP_UTF8, 0, wp.c_str(), -1,
                                              nullptr, 0, nullptr, nullptr);
                      if (len > 0) {
                        selected.resize(len - 1);
                        WideCharToMultiByte(CP_UTF8, 0, wp.c_str(), -1,
                                            &selected[0], len, nullptr,
                                            nullptr);
                      }
                      CoTaskMemFree(path_buf);
                    }
                    psi->Release();
                  }
                }
                pfd->Release();
              }
            } catch (...) {
            }

            if (!selected.empty()) {
              const std::filesystem::path sel(selected);
              const bool has_client =
                  std::filesystem::exists(sel / "BlackOps3.exe");
              const bool has_server = std::filesystem::exists(
                  sel / "BlackOps3_UnrankedDedicatedServer.exe");
              if (!has_client && !has_server) {
                std::lock_guard lock(folder_picker_mutex);
                folder_picker_result = "invalid";
              } else {
                const std::filesystem::path path_file =
                    game::get_appdata_path() / "user" / "game_path.txt";
                std::error_code ec;
                std::filesystem::create_directories(path_file.parent_path(),
                                                    ec);
                utils::io::write_file(path_file.string(), selected);
                SetCurrentDirectoryA(selected.c_str());

                std::lock_guard lock(folder_picker_mutex);
                folder_picker_result = selected;
              }
            } else {
              std::lock_guard lock(folder_picker_mutex);
              folder_picker_result = "cancelled";
            }

            CoUninitialize();
            folder_picker_done = true;
            folder_picker_busy = false;
          }).detach();

          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "getFolderPickerResult",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          if (!folder_picker_done.load())
            return CComVariant("pending");
          std::lock_guard lock(folder_picker_mutex);
          return CComVariant(folder_picker_result.c_str());
        });

    window.get_html_frame()->register_callback(
        "workshopRemove",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return {};
          return start_removing_item(params[0].get_string());
        });

    window.get_html_frame()->register_callback(
        "workshopRemoveAll",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          return start_removal(remove_all_items);
        });

    window.get_html_frame()->register_callback(
        "workshopRemoveByPath",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return {};
          return start_removing_path(params[0].get_string());
        });

    window.get_html_frame()->register_callback(
        "workshopList",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          std::lock_guard lock(library_list_mutex);
          if (!library_list_cache.empty())
            return launcher::workshop::utf8_variant(library_list_cache);
          return CComVariant("[]");
        });

    window.get_html_frame()->register_callback(
        "workshopListAsync",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          if (library_list_loading.exchange(true))
            return CComVariant("already_loading");
          std::thread([]() {
            try {
              refresh_library_list();
            } catch (const std::exception &e) {
              printf("Unable to list Workshop items: %s\n", e.what());
            }
            library_list_loading = false;
          }).detach();
          return CComVariant("started");
        });

    // `revision` changes whenever `workshopList` has something new
    window.get_html_frame()->register_callback(
        "workshopListState",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          const bool loading = library_list_loading.load();
          std::lock_guard lock(library_list_mutex);
          return CComVariant(
              std::format(R"({{"loading":{},"revision":{},"steamReached":{}}})",
                          loading, library_list_revision, library_steam_reached)
                  .c_str());
        });

    tasks::register_callbacks(window.get_html_frame());
    tasks::register_task(
        window.get_html_frame(), "getModeFilesInfo", tasks::access::read,
        [](const std::string &) { return get_mode_files_info(); });
    tasks::register_task(window.get_html_frame(), "removeModeFiles",
                         tasks::access::write, remove_mode_files);

    launcher::workshop::register_callbacks(window.get_html_frame());

    window.get_html_frame()->register_callback(
        "verifyGameFiles",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("");
          std::string modes = params[0].get_string();
          utils::string::trim(modes);
          if (modes.empty())
            return CComVariant("");
          if (verify_running.exchange(true))
            return CComVariant("already_running");
          reset_verify_status();
          std::thread(verify_game_thread, modes).detach();
          return CComVariant("started");
        });

    window.get_html_frame()->register_callback(
        "getVerifyStatus",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          std::lock_guard lock(verify_mutex);
          rapidjson::StringBuffer buf;
          rapidjson::Writer<rapidjson::StringBuffer> w(buf);
          w.StartObject();
          w.Key("message");
          w.String(verify_status_message.c_str());
          w.Key("progress");
          w.Double(verify_progress_percent);
          w.Key("details");
          w.String(verify_progress_details.c_str());
          w.Key("running");
          w.Bool(verify_running.load());
          w.Key("changedFiles");
          w.StartArray();
          for (const std::string &f : verify_changed_files)
            w.String(f.c_str());
          w.EndArray();
          w.EndObject();
          return CComVariant(
              std::string(buf.GetString(), buf.GetSize()).c_str());
        });

    window.get_html_frame()->register_callback(
        "cancelVerify",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          verify_cancel_requested = true;
          return CComVariant("cancel_requested");
        });

    window.get_html_frame()->register_callback(
        "getRemoveStatus",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          std::lock_guard lock(remove_status_mutex);
          rapidjson::StringBuffer buf;
          rapidjson::Writer<rapidjson::StringBuffer> w(buf);
          w.StartObject();
          w.Key("message");
          w.String(remove_status_message.c_str());
          w.Key("progress");
          w.Double(remove_progress_percent);
          w.Key("details");
          w.String(remove_progress_details.c_str());
          w.Key("running");
          w.Bool(remove_running.load());
          w.EndObject();
          return CComVariant(
              std::string(buf.GetString(), buf.GetSize()).c_str());
        });

    window.get_html_frame()->register_callback(
        "invoke", [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.size() < 1 || !params[0].is_string())
            return {};
          const std::string method = params[0].get_string();
          const std::string arg = (params.size() >= 2 && params[1].is_string())
                                      ? params[1].get_string()
                                      : "";
          if (method == "workshopRemove")
            return start_removing_item(arg);
          if (method == "workshopRemoveAll")
            return start_removal(remove_all_items);
          if (method == "workshopRemoveByPath")
            return start_removing_path(arg);
          return {};
        });

    window.get_html_frame()->register_callback(
        "readLaunchOptions",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          const std::optional<std::string> stored =
              utils::properties::load("launchOptions");
          if (!stored) {
            return CComVariant("");
          }
          return CComVariant(stored->c_str());
        });

    window.get_html_frame()->register_callback(
        "saveLaunchOptions",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");
          utils::properties::store("launchOptions", params[0].get_string());
          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "readLauncherSettings",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          const std::optional<std::string> stored =
              utils::properties::load("launcherUiSettings");
          return CComVariant(stored ? stored->c_str() : "");
        });

    window.get_html_frame()->register_callback(
        "saveLauncherSettings",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");
          const std::string data = params[0].get_string();
          rapidjson::Document document;
          if (document.Parse(data.c_str()).HasParseError() ||
              !document.IsObject())
            return CComVariant("invalid_json");
          utils::properties::store("launcherUiSettings", data);
          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "readBinds",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          return CComVariant(launcher_binds_json().c_str());
        });

    window.get_html_frame()->register_callback(
        "saveBind",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.size() < 2 || !params[0].is_string() ||
              !params[1].is_string())
            return CComVariant("error");
          std::string key = utils::string::to_lower(params[0].get_string());
          std::string command = params[1].get_string();
          utils::string::trim(key);
          utils::string::trim(command);
          if (!valid_bind_key(key))
            return CComVariant("invalid_key");
          if (!valid_bind_command(command))
            return CComVariant("invalid_command");
          std::map<std::string, std::string> binds = read_launcher_binds();
          binds[key] = command;
          return CComVariant(write_launcher_binds(binds) ? "ok"
                                                         : "write_error");
        });

    window.get_html_frame()->register_callback(
        "removeBind",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");
          std::string key = utils::string::to_lower(params[0].get_string());
          utils::string::trim(key);
          std::map<std::string, std::string> binds = read_launcher_binds();
          binds.erase(key);
          return CComVariant(write_launcher_binds(binds) ? "ok"
                                                         : "write_error");
        });

    window.get_html_frame()->register_callback(
        "readPlayerName",
        []([[maybe_unused]] const std::vector<html_argument> &params)
            -> CComVariant {
          return CComVariant(name::get_chosen_name().value_or("").c_str());
        });

    window.get_html_frame()->register_callback(
        "checkPlayerName",
        [](const std::vector<html_argument> &params) -> CComVariant {
          const bool usable = !params.empty() && params[0].is_string() &&
                              name::is_usable_name(params[0].get_string());
          return CComVariant(usable ? "ok" : "invalid_name");
        });

    window.get_html_frame()->register_callback(
        "savePlayerName",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (!params.empty() && params[0].is_string()) {
            name::choose_typed_name(params[0].get_string());
          }
          return CComVariant("");
        });

    const std::filesystem::path friends_file =
        std::filesystem::path("boiii_players") / "user" / "friends.json";

    window.get_html_frame()->register_callback(
        "readFriendIdentity",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          const game::XUID friend_code = auth::get_client_guid();
          if (friend_code == 0)
            return CComVariant("{}");

          rapidjson::Document doc(rapidjson::kObjectType);
          rapidjson::MemoryPoolAllocator<> &allocator = doc.GetAllocator();
          const std::string friend_code_string = std::to_string(friend_code);
          doc.AddMember("friend_code",
                        rapidjson::Value(friend_code_string.c_str(), allocator),
                        allocator);
          doc.AddMember(
              "name",
              rapidjson::Value("Your " BRAND_NAME " identity", allocator),
              allocator);

          rapidjson::StringBuffer buffer;
          rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
          doc.Accept(writer);
          return CComVariant(buffer.GetString());
        });

    window.get_html_frame()->register_callback(
        "readFriends",
        [friends_file](
            [[maybe_unused]] const std::vector<html_argument> &params)
            -> CComVariant {
          std::string data;
          if (!utils::io::read_file(friends_file.string(), &data) ||
              data.empty())
            return CComVariant("[]");

          rapidjson::Document doc;
          if (doc.Parse(data.c_str()).HasParseError() || !doc.IsArray())
            return CComVariant(data.c_str());

          bool modified = false;
          for (rapidjson::Document::ValueType &item : doc.GetArray()) {
            if (!item.IsObject())
              continue;
            const rapidjson::Document::MemberIterator si =
                item.FindMember("steam_id");
            if (si == item.MemberEnd())
              continue;
            if (si->value.IsUint64()) {
              char buf[32];
              std::snprintf(buf, sizeof(buf), "%llu", si->value.GetUint64());
              si->value.SetString(buf, doc.GetAllocator());
              modified = true;
            } else if (si->value.IsInt64()) {
              char buf[32];
              std::snprintf(buf, sizeof(buf), "%lld", si->value.GetInt64());
              si->value.SetString(buf, doc.GetAllocator());
              modified = true;
            }
          }

          if (modified) {
            rapidjson::StringBuffer sb;
            rapidjson::Writer<rapidjson::StringBuffer> w(sb);
            doc.Accept(w);
            std::string fixed(sb.GetString(), sb.GetSize());
            utils::io::write_file(friends_file.string(), fixed);
            return CComVariant(fixed.c_str());
          }

          return CComVariant(data.c_str());
        });

    window.get_html_frame()->register_callback(
        "writeFriends",
        [friends_file](
            const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");
          const std::string json_str = params[0].get_string();

          rapidjson::Document doc;
          if (doc.Parse(json_str.c_str()).HasParseError() || !doc.IsArray()) {
            return CComVariant("error");
          }

          const std::filesystem::path parent = friends_file.parent_path();
          if (!std::filesystem::exists(parent)) {
            std::filesystem::create_directories(parent);
          }

          utils::io::write_file(friends_file.string(), json_str);
          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "addFriend",
        [friends_file](
            const std::vector<html_argument> &params) -> CComVariant {
          if (params.size() < 2 || !params[0].is_string() ||
              !params[1].is_string())
            return CComVariant("error");

          const std::string steam_id_str = params[0].get_string();
          const std::string name = params[1].get_string();

          const game::XUID steam_id =
              std::strtoull(steam_id_str.c_str(), nullptr, 10);
          if (steam_id == 0)
            return CComVariant("error");

          rapidjson::Document doc;
          std::string data;
          if (utils::io::read_file(friends_file.string(), &data) &&
              !data.empty()) {
            if (doc.Parse(data.c_str()).HasParseError() || !doc.IsArray()) {
              // Keep the damaged list, someone may still want to repair it
              std::filesystem::path damaged = friends_file;
              damaged.replace_filename("friends.damaged.json");
              utils::io::write_file(damaged, data);
              doc.SetArray();
            }
          } else {
            doc.SetArray();
          }

          for (rapidjson::Document::ValueType &item : doc.GetArray()) {
            if (!item.IsObject())
              continue;
            const rapidjson::Document::ConstMemberIterator si =
                item.FindMember("steam_id");
            if (si != item.MemberEnd()) {
              std::uint64_t existing = 0;
              if (si->value.IsUint64())
                existing = si->value.GetUint64();
              else if (si->value.IsString())
                existing = std::strtoull(si->value.GetString(), nullptr, 10);
              if (existing == steam_id)
                return CComVariant("duplicate");
            }
          }

          rapidjson::Value entry(rapidjson::kObjectType);
          entry.AddMember(
              "steam_id",
              rapidjson::Value(steam_id_str.c_str(), doc.GetAllocator()),
              doc.GetAllocator());
          entry.AddMember("name",
                          rapidjson::Value(name.c_str(), doc.GetAllocator()),
                          doc.GetAllocator());
          doc.PushBack(entry, doc.GetAllocator());

          rapidjson::StringBuffer buf;
          rapidjson::Writer<rapidjson::StringBuffer> w(buf);
          doc.Accept(w);

          const std::filesystem::path parent = friends_file.parent_path();
          if (!std::filesystem::exists(parent))
            std::filesystem::create_directories(parent);
          utils::io::write_file(friends_file.string(),
                                std::string(buf.GetString(), buf.GetSize()));

          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "removeFriend",
        [friends_file](
            const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");

          const game::XUID steam_id =
              std::strtoull(params[0].get_string().c_str(), nullptr, 10);
          if (steam_id == 0)
            return CComVariant("error");

          rapidjson::Document doc;
          std::string data;
          if (!utils::io::read_file(friends_file.string(), &data) ||
              data.empty())
            return CComVariant("ok");
          if (doc.Parse(data.c_str()).HasParseError() || !doc.IsArray())
            return CComVariant("ok");

          for (rapidjson::SizeType i = 0; i < doc.Size(); ++i) {
            if (!doc[i].IsObject())
              continue;
            const rapidjson::Document::ConstMemberIterator si =
                doc[i].FindMember("steam_id");
            if (si == doc[i].MemberEnd())
              continue;

            std::uint64_t existing = 0;
            if (si->value.IsUint64())
              existing = si->value.GetUint64();
            else if (si->value.IsString())
              existing = std::strtoull(si->value.GetString(), nullptr, 10);

            if (existing == steam_id) {
              doc.Erase(doc.Begin() + i);
              break;
            }
          }

          rapidjson::StringBuffer buf;
          rapidjson::Writer<rapidjson::StringBuffer> w(buf);
          doc.Accept(w);
          utils::io::write_file(friends_file.string(),
                                std::string(buf.GetString(), buf.GetSize()));

          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "getGameSettings",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          rapidjson::StringBuffer buf;
          rapidjson::Writer<rapidjson::StringBuffer> w(buf);
          w.StartObject();

          char cwd[MAX_PATH] = {};
          GetCurrentDirectoryA(MAX_PATH, cwd);
          const std::filesystem::path config_path =
              std::filesystem::path(cwd) / "boiii_players" / "config.ini";

          if (std::filesystem::exists(config_path)) {
            std::string content;
            if (utils::io::read_file(config_path.string(), &content)) {
              auto extract = [&](const std::string_view &key) -> std::string {
                std::string pattern = std::string(key) + " = \"";
                const size_t pos = content.find(pattern);
                if (pos == std::string::npos)
                  return "";
                const size_t val_start = pos + pattern.size();
                const size_t val_end = content.find('"', val_start);
                if (val_end == std::string::npos)
                  return "";
                return content.substr(val_start, val_end - val_start);
              };

              constexpr std::string_view keys[] = {"MaxFPS",
                                                   "FOV",
                                                   "FullScreenMode",
                                                   "WindowSize",
                                                   "RefreshRate",
                                                   "Vsync",
                                                   "DrawFPS",
                                                   "SmoothFramerate",
                                                   "RestrictGraphicsOptions",
                                                   "MaxFrameLatency",
                                                   "VideoMemory",
                                                   "StreamMinResident"};
              for (const std::string_view &k : keys) {
                const std::string val = extract(k);
                if (!val.empty()) {
                  w.Key(k.data());
                  w.String(val.c_str());
                }
              }
            }
          }

          // Read g_password from config.cfg (server hosting password)
          const std::filesystem::path cfg_path = std::filesystem::path(cwd) /
                                                 "boiii_players" / "user" /
                                                 "config.cfg";
          if (std::filesystem::exists(cfg_path)) {
            std::string cfg_data;
            if (utils::io::read_file(cfg_path.string(), &cfg_data)) {
              auto extract_dvar = [&](const char *dvar_name) -> std::string {
                std::string pattern = std::string("set ") + dvar_name + " \"";
                const size_t pos = cfg_data.find(pattern);
                if (pos == std::string::npos)
                  return "";
                const size_t val_start = pos + pattern.size();
                const size_t val_end = cfg_data.find('"', val_start);
                if (val_end == std::string::npos)
                  return "";
                return cfg_data.substr(val_start, val_end - val_start);
              };

              const std::string pw = extract_dvar("g_password");
              w.Key("networkpassword");
              w.String(pw.c_str());

              const std::string net_pw = extract_dvar("net_password");
              w.Key("netpassword");
              w.String(net_pw.c_str());

              const std::string retry = extract_dvar("workshop_retry_attempts");
              w.Key("workshop_retry_attempts");
              w.String(retry.empty() ? "30" : retry.c_str());

              const std::string timeout = extract_dvar("workshop_timeout");
              w.Key("workshop_timeout");
              w.String(timeout.empty() ? "300" : timeout.c_str());
            }
          }

          const std::filesystem::path dll_bak =
              std::filesystem::path(cwd) / "d3dcompiler_46.dll.bak";
          w.Key("reduceStutter");
          w.Bool(std::filesystem::exists(dll_bak));

          const std::filesystem::path video_dir =
              std::filesystem::path(cwd) / "video";
          const std::filesystem::path intro_bak =
              video_dir / "BO3_Global_Logo_LogoSequence.mkv.bak";
          w.Key("skipIntro");
          w.Bool(std::filesystem::exists(intro_bak));

          bool all_skipped = false;
          if (std::filesystem::exists(video_dir)) {
            int mkv_count = 0, bak_count = 0;
            for (const std::filesystem::directory_entry &entry :
                 std::filesystem::directory_iterator(video_dir)) {
              const std::string ext = entry.path().extension().string();
              const std::string fn = entry.path().filename().string();
              if (ext == ".mkv")
                mkv_count++;
              if (fn.size() > 8 && fn.substr(fn.size() - 8) == ".mkv.bak")
                bak_count++;
            }
            all_skipped = (bak_count > 0 && mkv_count == 0);
          }
          w.Key("skipAllIntros");
          w.Bool(all_skipped);

          const std::filesystem::path settings_file =
              std::filesystem::path("boiii_players") / "user" /
              "launcher_settings.json";
          if (std::filesystem::exists(settings_file)) {
            std::string sdata;
            if (utils::io::read_file(settings_file.string(), &sdata)) {
              rapidjson::Document sdoc;
              if (!sdoc.Parse(sdata.c_str()).HasParseError() &&
                  sdoc.IsObject()) {
                for (auto it = sdoc.MemberBegin(); it != sdoc.MemberEnd();
                     ++it) {
                  if (!it->value.IsString())
                    continue;

                  const std::string key = it->name.GetString();
                  if (key == "asset_limits_enabled") {
                    w.Key("assetLimits");
                  } else if (key == "friends_only") {
                    w.Key("friendsOnly");
                  } else if (key == "disable_asset_pools" ||
                             key.starts_with("ap_")) {
                    w.Key(key.c_str());
                  } else {
                    continue;
                  }
                  w.String(it->value.GetString());
                }
              }
            }
          }

          w.EndObject();
          return CComVariant(
              std::string(buf.GetString(), buf.GetSize()).c_str());
        });

    window.get_html_frame()->register_callback(
        "setGameSetting",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.size() < 2 || !params[0].is_string() ||
              !params[1].is_string())
            return CComVariant("error");

          const std::string key = params[0].get_string();
          const std::string value = params[1].get_string();

          char cwd[MAX_PATH] = {};
          GetCurrentDirectoryA(MAX_PATH, cwd);

          if (key == "asset_limits_enabled" || key == "disable_asset_pools" ||
              key.starts_with("ap_")) {
            const std::filesystem::path path =
                std::filesystem::path("boiii_players") / "user" /
                "launcher_settings.json";
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);

            rapidjson::Document doc;
            std::string data;
            if (utils::io::read_file(path.string(), &data) && !data.empty()) {
              if (doc.Parse(data.c_str()).HasParseError() || !doc.IsObject())
                doc.SetObject();
            } else {
              doc.SetObject();
            }

            if (doc.HasMember(key.c_str()))
              doc[key.c_str()].SetString(value.c_str(), doc.GetAllocator());
            else
              doc.AddMember(rapidjson::Value(key.c_str(), doc.GetAllocator()),
                            rapidjson::Value(value.c_str(), doc.GetAllocator()),
                            doc.GetAllocator());

            rapidjson::StringBuffer sb;
            rapidjson::Writer<rapidjson::StringBuffer> w(sb);
            doc.Accept(w);
            return CComVariant(
                utils::io::write_file(path.string(),
                                      std::string(sb.GetString(), sb.GetSize()))
                    ? "ok"
                    : "write_error");
          }

          if (key == "networkpassword" || key == "netpassword" ||
              key == "workshop_retry_attempts" || key == "workshop_timeout") {
            // Map setting key to dvar name
            std::string dvar_name;
            if (key == "networkpassword")
              dvar_name = "g_password";
            else if (key == "netpassword")
              dvar_name = "net_password";
            else
              dvar_name = key; // workshop_retry_attempts, workshop_timeout

            // A quote or a new line would start another command
            if (!valid_config_value(value))
              return CComVariant("invalid");

            const std::filesystem::path cfg_path = std::filesystem::path(cwd) /
                                                   "boiii_players" / "user" /
                                                   "config.cfg";
            std::string cfg_data;
            if (std::filesystem::exists(cfg_path))
              utils::io::read_file(cfg_path.string(), &cfg_data);

            std::string dvar_line = "set " + dvar_name + " \"" + value + "\"";
            std::string search = "set " + dvar_name + " \"";
            const size_t pos = cfg_data.find(search);
            if (pos != std::string::npos) {
              size_t line_end = cfg_data.find('\n', pos);
              if (line_end == std::string::npos)
                line_end = cfg_data.size();
              cfg_data.replace(pos, line_end - pos, dvar_line);
            } else {
              if (!cfg_data.empty() && cfg_data.back() != '\n')
                cfg_data += "\n";
              cfg_data += dvar_line + "\n";
            }
            utils::io::write_file(cfg_path.string(), cfg_data);
            return CComVariant("ok");
          }

          if (key == "friendsOnly") {
            // Store friends-only in launcher_settings.json (no game-side
            // equivalent)
            const std::filesystem::path path =
                std::filesystem::path("boiii_players") / "user" /
                "launcher_settings.json";
            std::error_code ec;
            std::filesystem::create_directories(path.parent_path(), ec);

            rapidjson::Document doc;
            std::string data;
            if (utils::io::read_file(path.string(), &data) && !data.empty()) {
              if (doc.Parse(data.c_str()).HasParseError())
                doc.SetObject();
            } else {
              doc.SetObject();
            }

            if (doc.HasMember("friends_only"))
              doc["friends_only"].SetString(value.c_str(), doc.GetAllocator());
            else
              doc.AddMember("friends_only",
                            rapidjson::Value(value.c_str(), doc.GetAllocator()),
                            doc.GetAllocator());

            rapidjson::StringBuffer sb;
            rapidjson::Writer<rapidjson::StringBuffer> w(sb);
            doc.Accept(w);
            utils::io::write_file(path.string(),
                                  std::string(sb.GetString(), sb.GetSize()));
            return CComVariant("ok");
          }

          // Anything else could add lines and sections of its own
          if (!valid_config_key(key) || !valid_config_value(value))
            return CComVariant("invalid");

          const std::filesystem::path config_path =
              std::filesystem::path(cwd) / "boiii_players" / "config.ini";
          if (!std::filesystem::exists(config_path))
            return CComVariant("no_config");

          std::string content;
          if (!utils::io::read_file(config_path.string(), &content))
            return CComVariant("read_error");

          std::string pattern = key + " = \"";
          const size_t pos = content.find(pattern);
          if (pos != std::string::npos) {
            const size_t val_start = pos + pattern.size();
            const size_t val_end = content.find('"', val_start);
            if (val_end != std::string::npos) {
              content.replace(val_start, val_end - val_start, value);
            }
          } else {
            if (!content.empty() && content.back() != '\n')
              content += "\n";
            content += key + " = \"" + value + "\"\n";
          }

          utils::io::write_file(config_path.string(), content);
          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "toggleReduceStutter",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");
          const bool enable = params[0].get_string() == "1";

          char cwd[MAX_PATH] = {};
          GetCurrentDirectoryA(MAX_PATH, cwd);
          const std::filesystem::path dll_file =
              std::filesystem::path(cwd) / "d3dcompiler_46.dll";
          const std::filesystem::path dll_bak =
              std::filesystem::path(cwd) / "d3dcompiler_46.dll.bak";

          try {
            if (enable) {
              if (std::filesystem::exists(dll_file))
                std::filesystem::rename(dll_file, dll_bak);
            } else {
              if (std::filesystem::exists(dll_bak))
                std::filesystem::rename(dll_bak, dll_file);
            }
            return CComVariant("ok");
          } catch (...) {
            return CComVariant("error");
          }
        });

    window.get_html_frame()->register_callback(
        "toggleSkipIntro",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");
          const bool enable = params[0].get_string() == "1";

          char cwd[MAX_PATH] = {};
          GetCurrentDirectoryA(MAX_PATH, cwd);
          const std::filesystem::path video_dir =
              std::filesystem::path(cwd) / "video";
          const std::filesystem::path intro =
              video_dir / "BO3_Global_Logo_LogoSequence.mkv";
          const std::filesystem::path intro_bak =
              video_dir / "BO3_Global_Logo_LogoSequence.mkv.bak";

          try {
            if (enable) {
              if (std::filesystem::exists(intro))
                std::filesystem::rename(intro, intro_bak);
            } else {
              if (std::filesystem::exists(intro_bak))
                std::filesystem::rename(intro_bak, intro);
            }
            return CComVariant("ok");
          } catch (...) {
            return CComVariant("error");
          }
        });

    window.get_html_frame()->register_callback(
        "toggleSkipAllIntros",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");
          const bool enable = params[0].get_string() == "1";

          char cwd[MAX_PATH] = {};
          GetCurrentDirectoryA(MAX_PATH, cwd);
          const std::filesystem::path video_dir =
              std::filesystem::path(cwd) / "video";

          if (!std::filesystem::exists(video_dir))
            return CComVariant("no_video_dir");

          try {
            if (enable) {
              for (const std::filesystem::directory_entry &entry :
                   std::filesystem::directory_iterator(video_dir)) {
                if (entry.path().extension() == ".mkv") {
                  std::filesystem::path bak = entry.path();
                  bak += ".bak";
                  if (!std::filesystem::exists(bak))
                    std::filesystem::rename(entry.path(), bak);
                }
              }
            } else {
              for (const std::filesystem::directory_entry &entry :
                   std::filesystem::directory_iterator(video_dir)) {
                const std::string fn = entry.path().filename().string();
                if (fn.size() > 8 && fn.substr(fn.size() - 8) == ".mkv.bak") {
                  std::filesystem::path restored =
                      entry.path().parent_path() / fn.substr(0, fn.size() - 4);
                  if (!std::filesystem::exists(restored))
                    std::filesystem::rename(entry.path(), restored);
                }
              }
            }
            return CComVariant("ok");
          } catch (...) {
            return CComVariant("error");
          }
        });

    window.get_html_frame()->register_callback(
        "applyGraphicsPreset",
        [](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string())
            return CComVariant("error");
          const std::string preset = params[0].get_string();

          char cwd[MAX_PATH] = {};
          GetCurrentDirectoryA(MAX_PATH, cwd);
          const std::filesystem::path config_path =
              std::filesystem::path(cwd) / "boiii_players" / "config.ini";

          if (!std::filesystem::exists(config_path))
            return CComVariant("no_config");

          std::string content;
          if (!utils::io::read_file(config_path.string(), &content))
            return CComVariant("read_error");

          auto set_value = [&](const std::string &k, const std::string &v) {
            std::string pat = k + " = \"";
            const size_t pos = content.find(pat);
            if (pos != std::string::npos) {
              const size_t vs = pos + pat.size();
              const size_t ve = content.find('"', vs);
              if (ve != std::string::npos)
                content.replace(vs, ve - vs, v);
            } else {
              if (!content.empty() && content.back() != '\n')
                content += "\n";
              content += k + " = \"" + v + "\"\n";
            }
          };

          if (preset == "smooth") {
            set_value("SmoothFramerate", "1");
            set_value("MaxFrameLatency", "4");
            set_value("SerializeRender", "0");
            set_value("VideoMemory", "1");
            set_value("StreamMinResident", "0");
            set_value("RestrictGraphicsOptions", "0");
            set_value("Vsync", "1");
            set_value("BackbufferCount", "3");
            set_value("DisableDynamicLightShadows", "1");
            set_value("DisableDynamicSunShadows", "1");
            set_value("VolumetricLightingEnabled", "0");
            set_value("AATechnique", "FXAA");
            set_value("SSAOTechnique", "GTAO Low Quality");
            set_value("MotionBlur", "Off");
            set_value("SubsurfaceScattering", "0");
          } else if (preset == "lowlatency") {
            set_value("SmoothFramerate", "0");
            set_value("MaxFrameLatency", "1");
            set_value("SerializeRender", "2");
            set_value("VideoMemory", "0.75");
            set_value("StreamMinResident", "1");
            set_value("RestrictGraphicsOptions", "0");
            set_value("Vsync", "0");
            set_value("BackbufferCount", "2");
            set_value("DisableDynamicLightShadows", "1");
            set_value("DisableDynamicSunShadows", "1");
            set_value("VolumetricLightingEnabled", "0");
            set_value("AATechnique", "FXAA");
            set_value("SSAOTechnique", "GTAO Low Quality");
            set_value("MotionBlur", "Off");
            set_value("SubsurfaceScattering", "0");
          } else {
            return CComVariant("unknown_preset");
          }

          utils::io::write_file(config_path.string(), content);
          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "runDiagnostics",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          const std::filesystem::path &game_path = game::get_game_path();
          const std::filesystem::path &appdata_path = game::get_appdata_path();
          rapidjson::StringBuffer buffer;
          rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
          writer.StartObject();
          writer.Key("gamePath");
          writer.String(game_path.string().c_str());
          writer.Key("appDataPath");
          writer.String(appdata_path.string().c_str());
          writer.Key("checks");
          writer.StartArray();

          const auto add_check = [&](const char *name, const char *status,
                                     const std::string &details) {
            writer.StartObject();
            writer.Key("name");
            writer.String(name);
            writer.Key("status");
            writer.String(status);
            writer.Key("details");
            writer.String(details.c_str());
            writer.EndObject();
          };

          std::error_code filesystem_error;
          const std::filesystem::path game_exe = game_path / "BlackOps3.exe";
          const bool has_game =
              std::filesystem::is_regular_file(game_exe, filesystem_error);
          add_check("Game executable", has_game ? "ok" : "error",
                    has_game ? game_exe.string()
                             : "BlackOps3.exe was not found");

          const std::filesystem::path ui_file =
              game::get_data_path() / "launcher" / "main.html";
          filesystem_error.clear();
          const bool has_ui =
              std::filesystem::is_regular_file(ui_file, filesystem_error);
          add_check("Launcher data", has_ui ? "ok" : "error",
                    has_ui ? ui_file.parent_path().string()
                           : "Launcher UI data is missing or incomplete");

          const std::filesystem::path steamcmd_exe =
              game_path / "steamcmd" / "steamcmd.exe";
          filesystem_error.clear();
          const bool has_steamcmd =
              std::filesystem::is_regular_file(steamcmd_exe, filesystem_error);
          add_check("SteamCMD", has_steamcmd ? "ok" : "warning",
                    has_steamcmd
                        ? steamcmd_exe.string()
                        : "Not installed yet; it will download when needed");

          const std::filesystem::path workshop_root =
              game_path / "steamcmd" / "steamapps" / "workshop" / "downloads" /
              game::APP_ID_STR;
          filesystem_error.clear();
          const bool has_workshop_root =
              std::filesystem::is_directory(workshop_root, filesystem_error);
          add_check("Workshop staging folder",
                    has_workshop_root ? "ok" : "warning",
                    has_workshop_root
                        ? workshop_root.string()
                        : "Folder is missing; use Repair Workshop Folders");

          const std::filesystem::path &binds_file = get_binds_file();
          filesystem_error.clear();
          add_check(
              "Custom binds", "ok",
              std::filesystem::is_regular_file(binds_file, filesystem_error)
                  ? binds_file.string()
                  : "No custom binds saved yet");

          ULARGE_INTEGER available{};
          if (GetDiskFreeSpaceExW(game_path.c_str(), &available, nullptr,
                                  nullptr)) {
            const ULONGLONG free_space = available.QuadPart;
            add_check(
                "Free disk space",
                free_space >= 5ULL * 1024ULL * 1024ULL * 1024ULL ? "ok"
                                                                 : "warning",
                ::workshop::human_readable_size(free_space) + " available");
          }

          if (utils::nt::is_wine())
            add_check("Wine compatibility", "warning",
                      "Workshop downloads through SteamCMD may be unavailable");

          writer.EndArray();
          writer.EndObject();
          return CComVariant(
              std::string(buffer.GetString(), buffer.GetSize()).c_str());
        });

    window.get_html_frame()->register_callback(
        "repairWorkshopFolders",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          const std::filesystem::path &game_path = game::get_game_path();
          const std::array paths = {
              game_path / "mods", game_path / "usermaps",
              game_path / "boiii_players" / "user",
              game_path / "steamcmd" / "steamapps" / "workshop" / "downloads" /
                  game::APP_ID_STR,
              game_path / "steamcmd" / "steamapps" / "workshop" / "content" /
                  game::APP_ID_STR};
          for (const std::filesystem::path &path : paths) {
            std::error_code ec;
            std::filesystem::create_directories(path, ec);
            if (ec)
              return CComVariant("error");
          }
          return CComVariant("ok");
        });

    tasks::register_task(window.get_html_frame(), "clearProfileData",
                         tasks::access::write,
                         [](const std::string &) -> std::string {
                           if (is_game_process_running())
                             return "game_running";
                           const std::filesystem::path profile = profile_path();
                           if (profile.filename() != "boiii_players")
                             return "invalid_path";
                           std::error_code ec;
                           if (std::filesystem::exists(profile, ec)) {
                             back_up_profile("-before-clear");
                             std::filesystem::remove_all(profile, ec);
                           }
                           return ec ? "error" : "ok";
                         });

    tasks::register_task(
        window.get_html_frame(), "getStorageUsage", tasks::access::read,
        [](const std::string &) -> std::string {
          constexpr auto old_age = std::chrono::days(7);
          const auto now = std::filesystem::file_time_type::clock::now();
          std::error_code ec;

          uint64_t crash_count = 0, crash_bytes = 0, old_count = 0,
                   old_bytes = 0;
          for (const std::filesystem::directory_entry &entry :
               std::filesystem::directory_iterator(crash_reports_path(), ec)) {
            if (!entry.is_regular_file(ec))
              continue;
            const uint64_t size = entry.file_size(ec);
            ++crash_count;
            crash_bytes += size;
            if (now - entry.last_write_time(ec) > old_age) {
              ++old_count;
              old_bytes += size;
            }
          }

          rapidjson::StringBuffer buffer;
          rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
          writer.StartObject();
          writer.Key("crashCount");
          writer.Uint64(crash_count);
          writer.Key("crashSize");
          writer.String(::workshop::human_readable_size(crash_bytes).c_str());
          writer.Key("oldCrashCount");
          writer.Uint64(old_count);
          writer.Key("oldCrashSize");
          writer.String(::workshop::human_readable_size(old_bytes).c_str());
          writer.Key("logsSize");
          writer.String(::workshop::human_readable_size(
                            measure_folder(game::get_game_path() / "logs").size)
                            .c_str());
          writer.Key("backupsSize");
          writer.String(::workshop::human_readable_size(
                            measure_folder(backups_path()).size)
                            .c_str());

          struct item {
            std::string name;
            uint64_t bytes;
          };
          std::vector<item> items;
          const std::filesystem::path &base = game::get_game_path();
          for (const std::filesystem::path &folder :
               {base / "mods", base / "usermaps",
                ::workshop::server_downloads_folder(game::ZoneType::MOD),
                ::workshop::server_downloads_folder(game::ZoneType::USERMAP)}) {
            for (const std::filesystem::directory_entry &entry :
                 std::filesystem::directory_iterator(folder, ec)) {
              if (!entry.is_directory(ec))
                continue;
              mod_item_info info{};
              const std::string name =
                  try_parse_workshop_json(entry, info)
                      ? strip_color_codes(info.name)
                      : path_to_utf8(entry.path().filename());
              items.push_back({name, measure_folder(entry).size});
            }
          }
          std::ranges::sort(items, [](const item &a, const item &b) {
            return a.bytes > b.bytes;
          });
          writer.Key("items");
          writer.StartArray();
          for (const item &entry : items) {
            writer.StartObject();
            writer.Key("name");
            writer.String(entry.name.c_str());
            writer.Key("size");
            writer.String(::workshop::human_readable_size(entry.bytes).c_str());
            writer.EndObject();
          }
          writer.EndArray();
          writer.EndObject();
          return {buffer.GetString(), buffer.GetSize()};
        });

    window.get_html_frame()->register_callback(
        "deleteOldCrashReports",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          constexpr auto old_age = std::chrono::days(7);
          const auto now = std::filesystem::file_time_type::clock::now();
          std::error_code ec;
          uint64_t count = 0, bytes = 0;
          for (const std::filesystem::directory_entry &entry :
               std::filesystem::directory_iterator(crash_reports_path(), ec)) {
            if (!entry.is_regular_file(ec) ||
                now - entry.last_write_time(ec) <= old_age)
              continue;
            const uint64_t size = entry.file_size(ec);
            std::error_code remove_error;
            if (std::filesystem::remove(entry.path(), remove_error)) {
              ++count;
              bytes += size;
            }
          }
          return CComVariant(std::format("{} {}", count,
                                         ::workshop::human_readable_size(bytes))
                                 .c_str());
        });

    tasks::register_task(window.get_html_frame(), "backUpProfile",
                         tasks::access::write, [](const std::string &) {
                           return path_to_utf8(back_up_profile().filename());
                         });

    window.get_html_frame()->register_callback(
        "listProfileBackups",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          std::vector<std::filesystem::directory_entry> backups;
          std::error_code ec;
          for (const std::filesystem::directory_entry &entry :
               std::filesystem::directory_iterator(backups_path(), ec)) {
            if (entry.is_regular_file(ec) && entry.path().extension() == ".zip")
              backups.push_back(entry);
          }
          std::ranges::sort(backups, [](const auto &a, const auto &b) {
            return a.path().filename() > b.path().filename();
          });

          rapidjson::StringBuffer buffer;
          rapidjson::Writer<rapidjson::StringBuffer> writer(buffer);
          writer.StartArray();
          for (const std::filesystem::directory_entry &entry : backups) {
            writer.StartObject();
            writer.Key("file");
            writer.String(entry.path().filename().string().c_str());
            writer.Key("size");
            writer.String(
                ::workshop::human_readable_size(entry.file_size(ec)).c_str());
            writer.EndObject();
          }
          writer.EndArray();
          return CComVariant(
              std::string(buffer.GetString(), buffer.GetSize()).c_str());
        });

    tasks::register_task(
        window.get_html_frame(), "restoreProfileBackup", tasks::access::write,
        [](const std::string &file) -> std::string {
          if (is_game_process_running())
            return "game_running";
          // Only names from listProfileBackups, never a path from elsewhere
          const std::filesystem::path name = path_from_utf8(file);
          if (name.has_parent_path() || name.extension() != ".zip")
            return "invalid";
          const std::filesystem::path backup = backups_path() / name;
          std::error_code ec;
          if (!std::filesystem::is_regular_file(backup, ec))
            return "invalid";
          back_up_profile("-before-restore");
          return restore_profile(backup) ? "ok" : "error";
        });

    window.get_html_frame()->register_callback(
        "openBackupsFolder",
        [](const std::vector<html_argument> & /*params*/) -> CComVariant {
          std::error_code ec;
          std::filesystem::create_directories(backups_path(), ec);
          ShellExecuteW(nullptr, L"open", backups_path().wstring().c_str(),
                        nullptr, nullptr, SW_SHOWNORMAL);
          return {};
        });

    window.get_html_frame()->register_callback(
        "launchGame",
        [&](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string() ||
              !name::choose_typed_name(params[0].get_string()))
            return CComVariant("invalid_name");

          std::string option_list{};
          if (params.size() >= 2 && params[1].is_string()) {
            option_list = params[1].get_string();
            utils::string::trim(option_list);
          }
          utils::properties::store("launchOptions", option_list);

          std::vector<std::string> opts;
          if (!option_list.empty()) {
            for (std::string &part : utils::string::split(option_list, ' ')) {
              std::string token = normalize_option_token(std::move(part));
              if (!token.empty())
                opts.emplace_back(std::move(token));
            }
          }

          tasks::wait_for_writes();
          relaunch_with_launch_options(opts);
          return CComVariant("ok");
        });

    window.get_html_frame()->register_callback(
        "runGame",
        [&](const std::vector<html_argument> &params) -> CComVariant {
          if (params.empty() || !params[0].is_string() ||
              !name::choose_typed_name(params[0].get_string()))
            return CComVariant("invalid_name");

          std::string option_list{};
          if (params.size() >= 2 && params[1].is_string()) {
            option_list = params[1].get_string();
            utils::string::trim(option_list);
          }

          utils::properties::store("launchOptions", option_list);

          launch_options->clear();
          if (!option_list.empty()) {
            for (std::string &part : utils::string::split(option_list, ' ')) {
              std::string token = normalize_option_token(std::move(part));
              if (!token.empty()) {
                launch_options->emplace_back(std::move(token));
              }
            }
          }

          if (!launch_options->empty()) {
            *run_game = false;
          } else {
            *run_game = true;
          }

          window.get_window()->close();
          return {};
        });

    // window.get_html_frame()->load_html(utils::nt::load_resource(MENU_MAIN));
    window.get_html_frame()->load_url(path_to_file_url(get_launcher_ui_file()));

    window::run();
    tasks::wait_for_writes();
  }

  if (!launch_options->empty()) {
    relaunch_with_launch_options(*launch_options);
    return false;
  }
  return *run_game;
}

const std::filesystem::path &get_launcher_ui_file() {
  static const std::filesystem::path result =
      game::get_data_path() / "launcher/main.html";
  return result;
}
} // namespace launcher
