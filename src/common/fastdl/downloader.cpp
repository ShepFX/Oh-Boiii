#include "downloader.hpp"

#include <brand.hpp>
#include <utils/cryptography.hpp>
#include <utils/http_file_server.hpp>
#include <utils/string.hpp>

#include <curl/curl.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <format>
#include <fstream>
#include <unordered_set>
#include <utility>

namespace fastdl {
namespace {
using namespace std::chrono_literals;

constexpr size_t MAX_MANIFEST_SIZE = 4 * 1024 * 1024;
constexpr uint64_t SPARE_DISK_SPACE = 256ull * 1024 * 1024;
constexpr int MAX_FAILURES_IN_A_ROW = 8;
constexpr std::chrono::minutes MAX_WAIT_FOR_SERVER{15};
constexpr std::chrono::hours MAX_STAGED_AGE{24 * 14};
constexpr long HTTP_OK = 200;
constexpr long HTTP_PARTIAL = 206;
constexpr long HTTP_RANGE_NOT_SATISFIABLE = 416;
constexpr long HTTP_UNAVAILABLE = 503;

struct cancelled {};

struct failure {
  std::string message;
};

void sleep(const std::chrono::milliseconds time, const std::stop_token &stop) {
  std::mutex mutex;
  std::condition_variable_any wake;
  std::unique_lock lock(mutex);
  wake.wait_for(lock, stop, time, [] { return false; });
  if (stop.stop_requested()) {
    throw cancelled{};
  }
}

std::string to_utf8(const std::filesystem::path &path) {
  const std::u8string text = path.generic_u8string();
  return {text.begin(), text.end()};
}

uint64_t add_capped(const uint64_t a, const uint64_t b) {
  return b > UINT64_MAX - a ? UINT64_MAX : a + b;
}

// A link or junction can lead out of the folder, so those don't count
bool is_plain_directory(const std::filesystem::path &path) {
#ifdef _WIN32
  const DWORD attributes = GetFileAttributesW(path.c_str());
  return attributes != INVALID_FILE_ATTRIBUTES &&
         (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0 &&
         (attributes & FILE_ATTRIBUTE_REPARSE_POINT) == 0;
#else
  std::error_code ec;
  return std::filesystem::is_directory(
      std::filesystem::symlink_status(path, ec));
#endif
}

bool is_ascii(const std::string_view text) {
  return std::ranges::all_of(
      text, [](const char c) { return static_cast<unsigned char>(c) < 0x80; });
}

// What a content folder has to hold, and nothing else
struct listed_files {
  std::filesystem::path folder;
  std::vector<std::filesystem::path> paths;
  // Relative to the folder, in lower case with forward slashes
  std::unordered_set<std::string> files;
  std::unordered_set<std::string> folders;

  static std::string key_of(const std::filesystem::path &relative) {
    return utils::string::to_lower(to_utf8(relative));
  }

  void add(const std::filesystem::path &path) {
    std::filesystem::path relative = path.lexically_relative(this->folder);
    this->paths.push_back(path);
    this->files.insert(key_of(relative));
    for (relative = relative.parent_path(); !relative.empty();
         relative = relative.parent_path()) {
      this->folders.insert(key_of(relative));
    }
  }

  // Windows ignores the case of more letters than to_lower knows. Also true
  // for a folder that holds a listed file.
  bool has_by_other_name(const std::filesystem::path &path) const {
    return std::ranges::any_of(this->paths, [&](std::filesystem::path listed) {
      for (; listed != this->folder && listed.has_relative_path();
           listed = listed.parent_path()) {
        std::error_code ec;
        if (std::filesystem::equivalent(listed, path, ec) && !ec) {
          return true;
        }
      }
      return false;
    });
  }

  // Adds what isn't listed, with the contents of a folder before the folder
  void find_others(const std::filesystem::path &in, const std::string &prefix,
                   const bool all, std::vector<std::filesystem::path> &others,
                   const std::stop_token &stop) const {
    std::error_code ec;
    for (std::filesystem::directory_iterator it(in, ec), end; !ec && it != end;
         it.increment(ec)) {
      if (stop.stop_requested()) {
        throw cancelled{};
      }
      const std::filesystem::path &path = it->path();
      const std::string key = prefix + key_of(path.filename());
      const bool is_folder = is_plain_directory(path);
      bool keep = !all && this->files.contains(key);
      bool look_inside = !all && this->folders.contains(key);
      if (!all && !keep && !look_inside && !is_ascii(key) &&
          this->has_by_other_name(path)) {
        keep = !is_folder;
        look_inside = is_folder;
      }
      if (keep) {
        continue;
      }
      if (is_folder) {
        this->find_others(path, key + "/", !look_inside, others, stop);
      }
      // A link that a listed file is reached through stays
      if (!look_inside) {
        others.push_back(path);
      }
    }
  }
};

struct response {
  bool completed{};
  bool rejected_by_sink{};
  // It led to an address the server may not use
  bool refused{};
  long status{};
  std::chrono::seconds retry_after{};
};

// One connection that's reused for all files
class http_session {
public:
  // Gets the status and a piece of the body. Returning false ends the transfer.
  using sink = std::function<bool(long status, std::string_view data)>;

  http_session(const std::stop_token &stop,
               const std::optional<ipv4_address> server)
      : stop_(stop), server_(server), curl_(curl_easy_init()) {
    if (!this->curl_) {
      throw failure{"Could not start the download."};
    }
  }
  ~http_session() { curl_easy_cleanup(this->curl_); }

  http_session(http_session &&) = delete;
  http_session(const http_session &) = delete;
  http_session &operator=(http_session &&) = delete;
  http_session &operator=(const http_session &) = delete;

  response get(const std::string &url, const uint64_t offset,
               const sink &on_data) {
    transfer current{.session = this, .on_data = &on_data};

    // Keeps the connection open
    curl_easy_reset(this->curl_);
    curl_easy_setopt(this->curl_, CURLOPT_URL, url.c_str());
    curl_easy_setopt(this->curl_, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(this->curl_, CURLOPT_USERAGENT, BRAND_FILE_NAME "/1.0");
    curl_easy_setopt(this->curl_, CURLOPT_PROTOCOLS_STR, "http,https");
    curl_easy_setopt(this->curl_, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(this->curl_, CURLOPT_MAXREDIRS, 5L);
    curl_easy_setopt(this->curl_, CURLOPT_REDIR_PROTOCOLS_STR, "http,https");
    // Sees every address before anything is sent to it, also after a redirect
    // and whatever a name stands for. A proxy would hide the address. The game
    // itself needs IPv4, so nobody depends on IPv6 here.
    curl_easy_setopt(this->curl_, CURLOPT_OPENSOCKETFUNCTION, on_open_socket);
    curl_easy_setopt(this->curl_, CURLOPT_OPENSOCKETDATA, &current);
    curl_easy_setopt(this->curl_, CURLOPT_PROXY, "");
    curl_easy_setopt(this->curl_, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
    curl_easy_setopt(this->curl_, CURLOPT_CONNECTTIMEOUT, 5L);
    curl_easy_setopt(this->curl_, CURLOPT_LOW_SPEED_LIMIT, 1L);
    curl_easy_setopt(this->curl_, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(this->curl_, CURLOPT_WRITEFUNCTION, on_write);
    curl_easy_setopt(this->curl_, CURLOPT_WRITEDATA, &current);
    curl_easy_setopt(this->curl_, CURLOPT_XFERINFOFUNCTION, on_progress);
    curl_easy_setopt(this->curl_, CURLOPT_XFERINFODATA, &current);
    curl_easy_setopt(this->curl_, CURLOPT_NOPROGRESS, 0L);
    if (offset > 0) {
      curl_easy_setopt(this->curl_, CURLOPT_RANGE,
                       (std::to_string(offset) + "-").c_str());
    }

    const CURLcode code = curl_easy_perform(this->curl_);
    if (this->stop_.stop_requested()) {
      throw cancelled{};
    }

    response result{};
    result.completed = code == CURLE_OK;
    result.rejected_by_sink = current.rejected;
    result.refused = !result.completed && current.refused;
    curl_easy_getinfo(this->curl_, CURLINFO_RESPONSE_CODE, &result.status);
    curl_off_t retry_after = 0;
    curl_easy_getinfo(this->curl_, CURLINFO_RETRY_AFTER, &retry_after);
    result.retry_after = std::chrono::seconds(retry_after);
    return result;
  }

private:
  struct transfer {
    http_session *session{};
    const sink *on_data{};
    bool rejected{};
    bool refused{};
  };

  static curl_socket_t on_open_socket(void *user, const curlsocktype purpose,
                                      curl_sockaddr *address) {
    transfer &current = *static_cast<transfer *>(user);
    if (purpose != CURLSOCKTYPE_IPCXN || address->family != AF_INET) {
      current.refused = true;
      return CURL_SOCKET_BAD;
    }
    sockaddr_in target{};
    std::memcpy(&target, &address->addr, sizeof(target));
    if (!may_download_from(ntohl(target.sin_addr.s_addr),
                           current.session->server_)) {
      current.refused = true;
      return CURL_SOCKET_BAD;
    }
    return socket(address->family, address->socktype, address->protocol);
  }

  static size_t on_write(char *data, const size_t size, const size_t count,
                         void *user) {
    transfer &current = *static_cast<transfer *>(user);
    long status = 0;
    curl_easy_getinfo(current.session->curl_, CURLINFO_RESPONSE_CODE, &status);
    if (!(*current.on_data)(status, {data, size * count})) {
      current.rejected = true;
      return 0;
    }
    return size * count;
  }

  static int on_progress(void *user, curl_off_t, curl_off_t, curl_off_t,
                         curl_off_t) {
    return static_cast<transfer *>(user)->session->stop_.stop_requested() ? 1
                                                                          : 0;
  }

  std::stop_token stop_;
  std::optional<ipv4_address> server_;
  CURL *curl_{};
};

struct pending_file {
  const content_file *file{};
  std::string url;
  std::filesystem::path target;
  // Set when another folder already has this file
  std::filesystem::path local_copy;
};

class content_download {
public:
  content_download(const download_request &request, const std::stop_token &stop)
      : request_(request), stop_(stop), http_(stop, request.server) {}

  std::vector<item_result> run() {
    std::vector<item_result> results(this->request_.items.size());
    std::vector<source> sources(this->request_.items.size());
    for (size_t i = 0; i < results.size(); ++i) {
      if (std::optional<source> found =
              this->find_source(this->request_.items[i])) {
        sources[i] = std::move(*found);
        results[i].available = true;
      }
    }

    this->start_checking(sources);
    std::vector<std::vector<pending_file>> pending(results.size());
    for (size_t i = 0; i < results.size(); ++i) {
      if (results[i].available) {
        pending[i] =
            this->compare(this->request_.items[i], sources[i], results[i]);
      }
    }

    std::vector<pending_file> all;
    for (const std::vector<pending_file> &files : pending) {
      all.insert(all.end(), files.begin(), files.end());
    }
    if (!all.empty()) {
      for (const pending_file &entry : all) {
        ++this->uses_[entry.file->sha1];
      }
      this->confirm_libraries(all);
      this->fetch(all);
      this->check_contents(all);
    }
    for (size_t i = 0; i < results.size(); ++i) {
      if (!results[i].available) {
        continue;
      }
      if (!pending[i].empty()) {
        this->install(pending[i], results[i].folder);
        results[i].changed = true;
      }
      // Another server may have left files here that this one doesn't have.
      // The player's own folders are theirs to fill.
      if (is_same_folder(results[i].folder, this->request_.items[i].target) &&
          this->remove_others(results[i].folder, sources[i],
                              pending[i].empty())) {
        results[i].changed = true;
      }
    }

    std::error_code ec;
    // Only if it's empty
    std::filesystem::remove(this->request_.staging, ec);
    return results;
  }

private:
  struct source {
    std::string url;
    std::vector<content_file> files;
  };

  const download_request &request_;
  std::stop_token stop_;
  http_session http_;
  download_progress progress_;
  // Base URLs that couldn't be reached. Trying them for every item takes long.
  std::unordered_set<std::string> unreachable_;
  // How many files still have to be installed from each staged one
  std::unordered_map<std::string, size_t> uses_;

  static bool is_same_folder(const std::filesystem::path &a,
                             const std::filesystem::path &b) {
    std::error_code ec;
    return a == b || (std::filesystem::equivalent(a, b, ec) && !ec);
  }

  void report() const {
    if (this->request_.report) {
      this->request_.report(this->progress_);
    }
  }

  void report(const download_phase phase) {
    this->progress_ = {.phase = phase};
    this->report();
  }

  std::optional<source> find_source(const content_item &item) {
    this->report(download_phase::connecting);
    for (const std::string &base : this->request_.base_urls) {
      if (this->unreachable_.contains(base)) {
        continue;
      }
      const std::string url =
          base + "/" + utils::http::encode_path(item.remote_path);
      if (std::optional<std::vector<content_file>> files =
              this->get_manifest(base, url + "/manifest.json")) {
        return source{url, std::move(*files)};
      }
    }
    return std::nullopt;
  }

  std::optional<std::vector<content_file>>
  get_manifest(const std::string &base, const std::string &url) {
    const auto deadline =
        std::chrono::steady_clock::now() + MAX_WAIT_FOR_SERVER;
    int failures = 0;
    while (true) {
      std::string json;
      const response answer =
          this->http_.get(url, 0, [&json](long, const std::string_view data) {
            json.append(data);
            return json.size() <= MAX_MANIFEST_SIZE;
          });
      if (answer.completed && answer.status == HTTP_OK) {
        return read_manifest(json);
      }
      if (answer.completed && answer.status == HTTP_UNAVAILABLE &&
          std::chrono::steady_clock::now() < deadline) {
        this->report(download_phase::waiting);
        sleep(std::clamp<std::chrono::seconds>(answer.retry_after, 2s, 30s),
              this->stop_);
        continue;
      }
      if (answer.refused) {
        if (this->request_.report_refused) {
          this->request_.report_refused(url);
        }
        this->unreachable_.insert(base);
        return std::nullopt;
      }
      // A connection that broke half way deserves another try, one that could
      // not be made is most likely blocked
      if (!answer.completed && answer.status != 0 && ++failures < 3) {
        sleep(1s, this->stop_);
        continue;
      }
      if (!answer.completed && answer.status == 0) {
        this->unreachable_.insert(base);
      }
      return std::nullopt;
    }
  }

  void start_checking(const std::vector<source> &sources) {
    this->report(download_phase::checking);
    for (const source &item : sources) {
      for (const content_file &file : item.files) {
        this->progress_.bytes_total += file.size;
      }
    }
    this->report();
  }

  bool matches(const std::filesystem::path &path, const content_file &file) {
    std::error_code ec;
    if (std::filesystem::file_size(path, ec) != file.size || ec) {
      return false;
    }
    const uint64_t done = this->progress_.bytes_done;
    const std::string sha1 =
        this->request_.hashes->get(path, this->stop_, [&](const uint64_t size) {
          this->progress_.bytes_done += size;
          this->report();
        });
    this->progress_.bytes_done =
        std::min(done + file.size, this->progress_.bytes_total);
    if (this->stop_.stop_requested()) {
      throw cancelled{};
    }
    return sha1 == file.sha1;
  }

  bool has_all_sizes(const std::filesystem::path &folder, const source &from) {
    return std::ranges::all_of(from.files, [&](const content_file &file) {
      std::error_code ec;
      const uintmax_t size =
          std::filesystem::file_size(find_file(folder, file.name), ec);
      return !ec && size == file.size;
    });
  }

  std::vector<pending_file> compare(const content_item &item,
                                    const source &from, item_result &result) {
    for (const std::filesystem::path &folder : item.existing) {
      if (this->has_all_sizes(folder, from) &&
          std::ranges::all_of(from.files, [&](const content_file &file) {
            return this->matches(find_file(folder, file.name), file);
          })) {
        result.folder = folder;
        return {};
      }
    }

    result.folder = item.target;
    std::vector<pending_file> pending;
    for (const content_file &file : from.files) {
      const std::filesystem::path target =
          item.target / std::u8string(file.name.begin(), file.name.end());
      if (this->matches(target, file)) {
        continue;
      }
      pending_file entry{
          .file = &file,
          .url = from.url + "/" + utils::http::encode_path(file.name),
          .target = target,
          .local_copy = {},
      };
      for (const std::filesystem::path &folder : item.existing) {
        const std::filesystem::path other = find_file(folder, file.name);
        if (other != target && this->matches(other, file)) {
          entry.local_copy = other;
          break;
        }
      }
      pending.push_back(std::move(entry));
    }

    // The game takes a folder with a workshop.json for complete
    std::ranges::stable_partition(pending, [](const pending_file &entry) {
      return !entry.file->name.ends_with("workshop.json");
    });
    return pending;
  }

  void confirm_libraries(const std::vector<pending_file> &files) {
    std::vector<std::string> libraries;
    for (const pending_file &entry : files) {
      if (is_library(entry.file->name)) {
        libraries.push_back(entry.file->name);
      }
    }
    if (!libraries.empty() && (!this->request_.allow_libraries ||
                               !this->request_.allow_libraries(libraries))) {
      throw cancelled{};
    }
  }

  std::filesystem::path staged_path(const content_file &file) const {
    return this->request_.staging / (file.sha1 + ".part");
  }

  void prepare_staging(const std::vector<pending_file> &files) const {
    remove_old_parts(this->request_.staging);

    std::error_code ec;
    std::filesystem::create_directories(this->request_.staging, ec);
    if (!std::filesystem::is_directory(this->request_.staging, ec)) {
      throw failure{"Could not create " + to_utf8(this->request_.staging) +
                    "."};
    }

    uint64_t needed = SPARE_DISK_SPACE;
    for (const pending_file &entry : files) {
      const uintmax_t staged =
          std::filesystem::file_size(this->staged_path(*entry.file), ec);
      needed = add_capped(
          needed, entry.file->size -
                      (ec ? 0 : std::min<uint64_t>(staged, entry.file->size)));
    }
    std::filesystem::space_info space =
        std::filesystem::space(this->request_.staging, ec);
    if (!ec && space.available < needed) {
      // What other downloads left unfinished is the first to go
      this->remove_other_parts(files);
      space = std::filesystem::space(this->request_.staging, ec);
    }
    if (!ec && space.available < needed) {
      throw failure{std::format(
          "Not enough disk space. Free up another {:.1f} GB and try again.",
          static_cast<double>(needed - space.available) /
              (1024.0 * 1024.0 * 1024.0))};
    }
  }

  void remove_other_parts(const std::vector<pending_file> &files) const {
    std::unordered_set<std::string> used;
    for (const pending_file &entry : files) {
      used.insert(to_utf8(this->staged_path(*entry.file).filename()));
    }
    std::vector<std::filesystem::path> others;
    std::error_code ec;
    for (std::filesystem::directory_iterator it(this->request_.staging, ec),
         end;
         !ec && it != end; it.increment(ec)) {
      if (it->path().extension() == ".part" &&
          !used.contains(to_utf8(it->path().filename()))) {
        others.push_back(it->path());
      }
    }
    for (const std::filesystem::path &path : others) {
      std::filesystem::remove(path, ec);
    }
  }

  void fetch(const std::vector<pending_file> &files) {
    this->prepare_staging(files);

    this->progress_ = {.phase = download_phase::downloading,
                       .file_count = files.size()};
    for (const pending_file &entry : files) {
      this->progress_.bytes_total += entry.file->size;
    }

    uint64_t done = 0;
    for (const pending_file &entry : files) {
      ++this->progress_.file_index;
      this->progress_.file = entry.file->name;
      this->progress_.bytes_done = done;
      this->report();
      if (entry.local_copy.empty()) {
        this->download(entry, done);
      } else {
        this->copy(entry, done);
      }
      done += entry.file->size;
    }
    this->progress_.bytes_done = done;
    this->report();
  }

  // The staged part of a file, hashed as it grows so that it doesn't have to be
  // read again at the end
  struct staged_file {
    std::filesystem::path path;
    uint64_t size{};
    utils::cryptography::sha1::hasher hasher;

    void clear() {
      std::error_code ec;
      std::filesystem::remove(this->path, ec);
      this->size = 0;
      this->hasher = {};
    }
  };

  // Continues with what an earlier attempt left behind
  staged_file open_staged(const content_file &file,
                          const uint64_t done_before) {
    staged_file staged{
        .path = this->staged_path(file), .size = 0, .hasher = {}};
    std::error_code ec;
    const uintmax_t size = std::filesystem::file_size(staged.path, ec);
    if (ec || size > file.size) {
      staged.clear();
      return staged;
    }

    std::ifstream in(staged.path, std::ios::binary);
    std::string chunk(1024 * 1024, '\0');
    while (in) {
      if (this->stop_.stop_requested()) {
        throw cancelled{};
      }
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      const size_t read = static_cast<size_t>(in.gcount());
      staged.hasher.update({chunk.data(), read});
      staged.size += read;
      this->progress_.bytes_done = done_before + staged.size;
      this->report();
    }
    if (staged.size != size) {
      staged.clear();
    }
    return staged;
  }

  void copy(const pending_file &entry, const uint64_t done_before) {
    const std::filesystem::path staged = this->staged_path(*entry.file);
    std::ifstream in(entry.local_copy, std::ios::binary);
    std::ofstream out(staged, std::ios::binary | std::ios::trunc);
    std::string chunk(1024 * 1024, '\0');
    uint64_t copied = 0;
    while (in && out) {
      if (this->stop_.stop_requested()) {
        throw cancelled{};
      }
      in.read(chunk.data(), static_cast<std::streamsize>(chunk.size()));
      out.write(chunk.data(), in.gcount());
      copied += static_cast<uint64_t>(in.gcount());
      this->progress_.bytes_done = done_before + copied;
      this->report();
    }
    out.close();
    if (!out || copied != entry.file->size) {
      throw failure{"Could not copy " + entry.file->name + "."};
    }
  }

  void download(const pending_file &entry, const uint64_t done_before) {
    const content_file &file = *entry.file;
    staged_file staged = this->open_staged(file, done_before);

    int failures = 0;
    bool started_over = false;
    while (true) {
      long status = HTTP_PARTIAL;
      std::chrono::seconds retry_after{};
      const uint64_t had = staged.size;
      if (staged.size < file.size) {
        const response answer = this->receive(entry, staged, done_before);
        if (answer.refused) {
          if (this->request_.report_refused) {
            this->request_.report_refused(entry.url);
          }
          throw failure{"The server's download address leads into a private "
                        "network, so it was blocked."};
        }
        status = answer.status;
        retry_after = answer.retry_after;
      } else if (file.size == 0) {
        std::ofstream(staged.path, std::ios::binary | std::ios::trunc);
      }

      if (staged.size == file.size) {
        if (staged.hasher.finish() == file.sha1) {
          return;
        }
        // Resumed from something else, or damaged on the way
        staged.clear();
        if (std::exchange(started_over, true)) {
          throw failure{"The server's copy of " + file.name +
                        " doesn't match its file list. The server owner may "
                        "be updating it, so try again in a minute."};
        }
        continue;
      }

      if (status == HTTP_RANGE_NOT_SATISFIABLE) {
        staged.clear();
      } else if (status >= 400 && status < 500 && status != 408 &&
                 status != 429) {
        throw failure{std::format("The server doesn't have {} (error {}).",
                                  file.name, status)};
      }
      failures = staged.size > had ? 0 : failures + 1;
      if (failures >= MAX_FAILURES_IN_A_ROW) {
        throw failure{"Lost the connection to the server. Join again to "
                      "continue where it stopped."};
      }
      const std::chrono::seconds backoff(1 << std::min(failures, 4));
      sleep(std::clamp<std::chrono::seconds>(retry_after, backoff, 30s),
            this->stop_);
    }
  }

  // Adds to the staged file
  response receive(const pending_file &entry, staged_file &staged,
                   const uint64_t done_before) {
    std::ofstream out(staged.path, std::ios::binary | std::ios::app);
    if (!out) {
      throw failure{"Could not write to " + to_utf8(staged.path) + "."};
    }

    const bool resuming = staged.size > 0;
    bool first = true;
    bool write_failed = false;
    const response answer = this->http_.get(
        entry.url, staged.size,
        [&](const long status, const std::string_view data) {
          if (status != HTTP_OK && status != HTTP_PARTIAL) {
            // An error page. The status says enough.
            return true;
          }
          if (std::exchange(first, false) && resuming && status == HTTP_OK) {
            // No support for ranges, so it's the whole file again
            out.close();
            out.open(staged.path, std::ios::binary | std::ios::trunc);
            staged.size = 0;
            staged.hasher = {};
          }
          if (data.size() > entry.file->size - staged.size) {
            return false;
          }
          out.write(data.data(), static_cast<std::streamsize>(data.size()));
          if (!out) {
            write_failed = true;
            return false;
          }
          staged.hasher.update(data);
          staged.size += data.size();
          this->progress_.bytes_received += data.size();
          this->progress_.bytes_done = done_before + staged.size;
          this->report();
          return true;
        });
    out.close();
    if (write_failed || !out) {
      throw failure{"Could not write to the disk. Check that it isn't full."};
    }
    if (answer.rejected_by_sink) {
      throw failure{"The server sent more data than expected for " +
                    entry.file->name + "."};
    }
    return answer;
  }

  // The player was only asked about the files that are called libraries
  void check_contents(const std::vector<pending_file> &files) const {
    for (const pending_file &entry : files) {
      const std::filesystem::path staged = this->staged_path(*entry.file);
      if (!is_library(entry.file->name) && has_program_code(staged)) {
        std::error_code ec;
        std::filesystem::remove(staged, ec);
        throw failure{"The server sent a program that is made to look like "
                      "another kind of file: " +
                      entry.file->name + ". Nothing was installed."};
      }
    }
  }

  void release(const std::filesystem::path &folder) {
    this->report(download_phase::installing);
    if (this->request_.release_folder &&
        !this->request_.release_folder(folder)) {
      throw failure{"The files are still in use by the game."};
    }
  }

  // Leaves the folder with the server's files only. Returns whether there was
  // anything else.
  bool remove_others(const std::filesystem::path &folder, const source &from,
                     const bool still_in_use) {
    listed_files listed{
        .folder = folder, .paths = {}, .files = {}, .folders = {}};
    for (const content_file &file : from.files) {
      listed.add(find_file(folder, file.name));
    }
    std::vector<std::filesystem::path> others;
    listed.find_others(folder, {}, false, others, this->stop_);
    if (others.empty()) {
      return false;
    }
    if (still_in_use) {
      this->release(folder);
    }
    for (const std::filesystem::path &path : others) {
      std::error_code ec;
      // Doesn't follow a link, and only takes a folder that's empty
      std::filesystem::remove(path, ec);
      if (ec) {
        throw failure{"Could not remove " + to_utf8(path) +
                      ", which isn't one of the server's files. Is it open in "
                      "another program?"};
      }
    }
    return true;
  }

  void install(const std::vector<pending_file> &files,
               const std::filesystem::path &folder) {
    this->release(folder);

    for (const pending_file &entry : files) {
      std::error_code ec;
      std::filesystem::create_directories(entry.target.parent_path(), ec);
      const std::filesystem::path staged = this->staged_path(*entry.file);
      // Some maps and mods ship the same file more than once
      const bool needed_again = --this->uses_[entry.file->sha1] > 0;
      // The game can take a moment to close its files after unloading
      for (int attempt = 0;; ++attempt) {
        if (needed_again) {
          std::filesystem::copy_file(
              staged, entry.target,
              std::filesystem::copy_options::overwrite_existing, ec);
        } else {
          std::filesystem::rename(staged, entry.target, ec);
        }
        if (!ec) {
          break;
        }
        if (attempt == 40) {
          throw failure{"Could not replace " + to_utf8(entry.target) +
                        ". Is it open in another program?"};
        }
        sleep(250ms, this->stop_);
      }
      this->request_.hashes->put(entry.target, entry.file->sha1);
    }
  }
};
} // namespace

void remove_old_parts(const std::filesystem::path &staging) {
  const auto oldest =
      std::filesystem::file_time_type::clock::now() - MAX_STAGED_AGE;
  std::vector<std::filesystem::path> old;
  std::error_code ec;
  for (std::filesystem::directory_iterator it(staging, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code file_ec;
    if (it->path().extension() == ".part" &&
        it->last_write_time(file_ec) < oldest && !file_ec) {
      old.push_back(it->path());
    }
  }
  for (const std::filesystem::path &path : old) {
    std::filesystem::remove(path, ec);
  }
  // Only if it's empty
  std::filesystem::remove(staging, ec);
}

download_result download_content(const download_request &request,
                                 const std::stop_token &stop) {
  download_result result{};
  try {
    result.items = content_download(request, stop).run();
    result.outcome = download_outcome::ready;
  } catch (const cancelled &) {
    result.outcome = download_outcome::cancelled;
  } catch (const failure &error) {
    result.outcome = download_outcome::failed;
    result.error = error.message;
  } catch (const std::exception &error) {
    result.outcome = download_outcome::failed;
    result.error = error.what();
  }
  request.hashes->save();
  return result;
}
} // namespace fastdl
