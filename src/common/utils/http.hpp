#pragma once

#include <functional>
#include <future>
#include <optional>
#include <string>
#include <unordered_map>

namespace utils::http {

constexpr const char *PREFERRED_ACCEPT_ENCODING_HEADER =
    "zstd;q=1.0,gzip;q=0.9,br;q=0.8,deflate;q=0.7,identity;q=0.5";

using headers = std::unordered_map<std::string, std::string>;

// With redirected_to, a redirect isn't followed. It gets the address the
// server sent us on to, or nothing if it didn't, for the caller to check.
std::optional<std::string>
get_data(const std::string_view &url, const headers &headers = {},
         const std::function<void(size_t)> &callback = {}, uint32_t retries = 2,
         std::string *redirected_to = nullptr);
// POST with application/x-www-form-urlencoded body. Returns response body on
// 200, nullopt on any failure. No throw.
std::optional<std::string> post_data(const std::string_view &url,
                                     const std::string &post_body,
                                     uint32_t timeout_sec = 5);
// Stream download with progress (bytes received) and chunk write callback.
// Returns CURLcode (CURLE_OK on success). With a stall timeout, a server that
// can't be reached or sends nothing for that many seconds counts as a failure.
int get_data_stream(
    const std::string_view &url, const headers &headers = {},
    const std::function<void(size_t, size_t)> &progress_cb = {},
    const std::function<void(const char *, size_t)> &write_cb = {},
    uint32_t retries = 2, uint32_t stall_timeout_sec = 0);
std::future<std::optional<std::string>>
get_data_async(const std::string_view &url, const headers &headers = {});
} // namespace utils::http
