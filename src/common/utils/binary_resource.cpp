#include "binary_resource.hpp"

#include "io.hpp"
#include "nt.hpp"

#include <brand.hpp>

#include <algorithm>
#include <format>
#include <shlobj.h>

namespace utils {
namespace {
std::string get_temp_folder() {
  char path[MAX_PATH] = {0};
  if (!GetTempPathA(sizeof(path), path)) {
    throw std::runtime_error("Unable to get temp path");
  }

  return path;
}

// Only this user can write here, unlike a temp folder that was redirected
std::string get_extraction_folder() {
  char path[MAX_PATH] = {0};
  if (FAILED(SHGetFolderPathA(nullptr, CSIDL_LOCAL_APPDATA, nullptr,
                              SHGFP_TYPE_CURRENT, path)) ||
      !path[0]) {
    return get_temp_folder();
  }

  return std::string(path) + "\\" BRAND_FILE_NAME "\\";
}

uint64_t hash_of(const std::string &data) {
  uint64_t hash = 0xcbf29ce484222325;
  for (const char c : data) {
    hash = (hash ^ static_cast<uint8_t>(c)) * 0x100000001b3;
  }
  return hash;
}

// Keeps the file open, so that it can't be changed, replaced or moved between
// this check and its use. The handle is meant to stay open.
bool lock_if_equal(const std::string &file_path, const std::string &data) {
  const HANDLE file =
      CreateFileA(file_path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                  OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE) {
    return false;
  }

  LARGE_INTEGER size{};
  bool equal = GetFileSizeEx(file, &size) != FALSE &&
               static_cast<uint64_t>(size.QuadPart) == data.size();
  std::string current(data.size(), '\0');
  size_t offset = 0;
  while (equal && offset < current.size()) {
    DWORD read = 0;
    const DWORD wanted = static_cast<DWORD>(
        std::min<size_t>(current.size() - offset, 1024 * 1024));
    equal = ReadFile(file, current.data() + offset, wanted, &read, nullptr) !=
                FALSE &&
            read != 0;
    offset += read;
  }
  if (!equal || current != data) {
    CloseHandle(file);
    return false;
  }
  return true;
}

// A file with other content is never used, whether it can be replaced or not
std::string write_verified_file(const std::string &file,
                                const std::string &data) {
  const size_t dot = file.find_last_of('.');
  const std::string stem = file.substr(0, dot);
  const std::string extension =
      dot == std::string::npos ? std::string{} : file.substr(dot);
  const std::string name = stem + "-" + std::format("{:016x}", hash_of(data));

  // A user name the system's code page can't spell makes the first one fail
  for (const std::string &folder :
       {get_extraction_folder(), get_temp_folder()}) {
    const std::string base = folder + name;
    for (int attempt = 0; attempt < 4; ++attempt) {
      // The usual name may be taken by something that can't be replaced
      const std::string file_path =
          attempt == 0 ? base + extension
                       : base +
                             std::format("-{:x}-{:x}-{}", GetCurrentProcessId(),
                                         GetTickCount64(), attempt) +
                             extension;
      if (lock_if_equal(file_path, data)) {
        return file_path;
      }
      if (io::write_file(file_path, data) && lock_if_equal(file_path, data)) {
        return file_path;
      }
    }
  }

  throw std::runtime_error("Failed to write file: " + name + extension);
}
} // namespace

binary_resource::binary_resource(const int id, std::string file)
    : filename_(std::move(file)) {
  this->resource_ = nt::load_resource(id);

  if (this->resource_.empty()) {
    throw std::runtime_error("Unable to load resource: " + std::to_string(id));
  }
}

std::string binary_resource::get_extracted_file() {
  if (this->path_.empty()) {
    this->path_ = write_verified_file(this->filename_, this->resource_);
  }

  return this->path_;
}

const std::string &binary_resource::get_data() const { return this->resource_; }
} // namespace utils
