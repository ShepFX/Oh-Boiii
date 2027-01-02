#include <std_include.hpp>

#include "workshop.hpp"

#include <fastdl/content.hpp>
#include <utils/cryptography.hpp>
#include <utils/http.hpp>
#include <utils/io.hpp>

#include <curl/curl.h>
#include <lzma.h>
#include <rapidjson/document.h>
#include <tomcrypt.h>
#include <winhttp.h>
#include <winioctl.h>
#include <zlib.h>
#include <zstd.h>

#pragma comment(lib, "winhttp.lib")

namespace workshop {
namespace {
constexpr uint32_t PROTO_MASK = 0x80000000u;
constexpr uint32_t EMSG_MULTI = 1;
constexpr uint32_t EMSG_HEARTBEAT = 703;
constexpr uint32_t EMSG_LOGON_RESPONSE = 751;
constexpr uint32_t EMSG_SERVICE_METHOD_CALL = 151;
constexpr uint32_t EMSG_SERVICE_METHOD_RESPONSE = 147;
constexpr uint32_t EMSG_DEPOT_KEY = 5438;
constexpr uint32_t EMSG_DEPOT_KEY_RESPONSE = 5439;
constexpr uint32_t EMSG_LOGON = 5514;
constexpr uint32_t EMSG_HELLO = 9805;
constexpr uint32_t PROTOCOL = 65581;
constexpr uint64_t JOB_NONE = 0xFFFFFFFFFFFFFFFFULL;
constexpr uint64_t ANON_STEAMID = 0x01A0000000000000ULL;
constexpr uint32_t EOS_WIN10 = 16;
constexpr uint32_t MANIFEST_PAYLOAD_MAGIC = 0x71F617D0u;
constexpr uint32_t MANIFEST_METADATA_MAGIC = 0x1F4812BEu;
constexpr uint32_t MANIFEST_SIGNATURE_MAGIC = 0x1B81B817u;
constexpr uint32_t MANIFEST_END_MAGIC = 0x32C415ABu;
constexpr uint32_t DIR_FLAG = 64;
constexpr unsigned MAX_WORKERS = 8;
constexpr int CHUNK_ATTEMPTS = 10;
constexpr int MAX_COLLECTION_DEPTH = 4;
constexpr size_t MAX_COLLECTION_ITEMS = 1000;

struct context {
  const download_job &job;
  cdn_progress &progress;
  // Every file that belongs to the item, as returned by comparable
  std::unordered_set<std::wstring> &expected;

  bool cancelled() const { return job.cancel && job.cancel->load(); }

  void wait_while_paused() const {
    while (job.pause && job.pause->load() && !cancelled()) {
      std::this_thread::sleep_for(200ms);
    }
  }
};

// Windows doesn't tell upper from lower case in paths
std::wstring comparable(const std::filesystem::path &path) {
  std::wstring text = path.lexically_normal().generic_wstring();
  std::ranges::transform(text, text.begin(), ::towlower);
  return text;
}

uint32_t rd_u32(const uint8_t *p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) |
         (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t rd_u64(const uint8_t *p) {
  return static_cast<uint64_t>(rd_u32(p)) |
         (static_cast<uint64_t>(rd_u32(p + 4)) << 32);
}

bool is_zip(const uint8_t *b, size_t n) {
  return n >= 4 && b[0] == 'P' && b[1] == 'K' && b[2] == 0x03 && b[3] == 0x04;
}

void wr_u32(std::string &o, uint32_t v) {
  for (int i = 0; i < 4; ++i)
    o.push_back(static_cast<char>(v >> (i * 8)));
}

void pb_varint(std::string &o, uint64_t v) {
  while (v >= 0x80) {
    o.push_back(static_cast<char>((v & 0x7F) | 0x80));
    v >>= 7;
  }
  o.push_back(static_cast<char>(v));
}

void pb_tag(std::string &o, uint32_t field, uint32_t wt) {
  pb_varint(o, (static_cast<uint64_t>(field) << 3) | wt);
}

void pb_uint(std::string &o, uint32_t field, uint64_t v) {
  pb_tag(o, field, 0);
  pb_varint(o, v);
}

void pb_fixed64(std::string &o, uint32_t field, uint64_t v) {
  pb_tag(o, field, 1);
  wr_u32(o, static_cast<uint32_t>(v));
  wr_u32(o, static_cast<uint32_t>(v >> 32));
}

void pb_bytes(std::string &o, uint32_t field, const std::string_view &s) {
  pb_tag(o, field, 2);
  pb_varint(o, s.size());
  o.append(s);
}

struct pb_in {
  const uint8_t *p{};
  const uint8_t *end{};

  bool read_var(uint64_t &out) {
    out = 0;
    for (int shift = 0; p < end && shift <= 63; shift += 7) {
      const uint8_t b = *p++;
      out |= static_cast<uint64_t>(b & 0x7F) << shift;
      if ((b & 0x80) == 0)
        return true;
    }
    return false;
  }

  bool read_fixed64(uint64_t &out) {
    if (end - p < 8)
      return false;
    out = rd_u64(p);
    p += 8;
    return true;
  }

  bool get_len(pb_in &inner) {
    uint64_t n = 0;
    if (!read_var(n) || static_cast<uint64_t>(end - p) < n)
      return false;
    inner = {p, p + n};
    p = inner.end;
    return true;
  }

  std::string read_bytes() {
    pb_in inner;
    return get_len(inner) ? inner.str() : std::string{};
  }

  std::string str() const {
    return {reinterpret_cast<const char *>(p), static_cast<size_t>(end - p)};
  }

  bool skip(uint32_t wt) {
    uint64_t dummy = 0;
    pb_in inner;
    switch (wt) {
    case 0:
      return read_var(dummy);
    case 1:
      return read_fixed64(dummy);
    case 2:
      return get_len(inner);
    case 5:
      if (end - p < 4)
        return false;
      p += 4;
      return true;
    default:
      return false;
    }
  }

  template <typename F> void fields(F &&handle) {
    uint64_t tag = 0;
    while (p < end && read_var(tag)) {
      const uint32_t field = static_cast<uint32_t>(tag >> 3);
      const uint32_t wt = static_cast<uint32_t>(tag & 7);
      if (!handle(field, wt) && !skip(wt))
        return;
    }
  }

  uint64_t var() {
    uint64_t v = 0;
    read_var(v);
    return v;
  }
};

pb_in as_in(const std::string_view &s) {
  const uint8_t *p = reinterpret_cast<const uint8_t *>(s.data());
  return {p, p + s.size()};
}

std::string inflate_window(const uint8_t *data, size_t n, int window_bits,
                           size_t expect) {
  z_stream s{};
  if (inflateInit2(&s, window_bits) != Z_OK)
    return {};
  s.next_in = const_cast<Bytef *>(data);
  s.avail_in = static_cast<uInt>(n);
  std::string out(expect ? expect : n * 4 + 256, '\0');
  int rc = Z_OK;
  while (rc != Z_STREAM_END) {
    if (s.total_out >= out.size())
      out.resize(out.size() * 2 + 256);
    s.next_out = reinterpret_cast<Bytef *>(out.data() + s.total_out);
    s.avail_out = static_cast<uInt>(out.size() - s.total_out);
    rc = inflate(&s, Z_NO_FLUSH);
    if (rc != Z_OK && rc != Z_STREAM_END) {
      inflateEnd(&s);
      return {};
    }
  }
  out.resize(s.total_out);
  inflateEnd(&s);
  return out;
}

std::string unzip_first_entry(const std::string_view &blob) {
  const uint8_t *b = reinterpret_cast<const uint8_t *>(blob.data());
  if (blob.size() < 30 || !is_zip(b, blob.size()))
    return {};
  const uint16_t method = static_cast<uint16_t>(b[8] | (b[9] << 8));
  const uint32_t comp_size = rd_u32(b + 18);
  const uint32_t uncomp_size = rd_u32(b + 22);
  const size_t data_off = 30ull + static_cast<uint16_t>(b[26] | (b[27] << 8)) +
                          static_cast<uint16_t>(b[28] | (b[29] << 8));
  if (blob.size() < data_off)
    return {};
  size_t n = blob.size() - data_off;
  if (comp_size > 0 && comp_size <= n)
    n = comp_size;
  if (method == 0)
    return std::string(blob.substr(data_off, n));
  if (method == 8)
    return inflate_window(b + data_off, n, -MAX_WBITS, uncomp_size);
  return {};
}

bool aes256_decrypt(const std::string_view &key, const uint8_t *data,
                    size_t len, std::string &out) {
  if (key.size() != 32 || len < 32 || (len % 16) != 0)
    return false;
  register_cipher(&aes_desc);
  const int idx = find_cipher("aes");
  const uint8_t *k = reinterpret_cast<const uint8_t *>(key.data());

  uint8_t iv[16];
  symmetric_ECB ecb{};
  if (idx < 0 || ecb_start(idx, k, 32, 0, &ecb) != CRYPT_OK)
    return false;
  ecb_decrypt(data, iv, 16, &ecb);
  ecb_done(&ecb);

  std::string buf(len - 16, '\0');
  symmetric_CBC cbc{};
  if (cbc_start(idx, iv, k, 32, 0, &cbc) != CRYPT_OK)
    return false;
  const bool ok =
      cbc_decrypt(data + 16, reinterpret_cast<uint8_t *>(buf.data()),
                  static_cast<unsigned long>(buf.size()), &cbc) == CRYPT_OK;
  cbc_done(&cbc);
  if (!ok)
    return false;

  const uint8_t pad = static_cast<uint8_t>(buf.back());
  if (pad == 0 || pad > 16)
    return false;
  for (size_t i = 0; i < pad; ++i) {
    if (static_cast<uint8_t>(buf[buf.size() - 1 - i]) != pad)
      return false;
  }
  buf.resize(buf.size() - pad);
  out = std::move(buf);
  return true;
}

std::string to_hex(const std::string_view &bytes) {
  static constexpr char digits[] = "0123456789abcdef";
  std::string hex;
  for (const char c : bytes) {
    hex.push_back(digits[static_cast<uint8_t>(c) >> 4]);
    hex.push_back(digits[static_cast<uint8_t>(c) & 0xF]);
  }
  return hex;
}

std::string make_machine_id() {
  const auto random_hex = [] {
    uint8_t b[20];
    utils::cryptography::random::get_data(b, sizeof(b));
    return to_hex(std::string(reinterpret_cast<char *>(b), sizeof(b)));
  };
  std::string id;
  id.push_back('\0');
  id += "MessageObject";
  id.push_back('\0');
  for (const char *key : {"BB3", "FF2", "3B3"}) {
    id.push_back('\1');
    id += key;
    id.push_back('\0');
    id += random_hex();
    id.push_back('\0');
  }
  id.push_back('\b');
  id.push_back('\b');
  return id;
}

bool lzma_decode(const uint8_t *props, const uint8_t *src, size_t src_len,
                 uint8_t *dst, size_t dst_len) {
  lzma_filter filters[] = {{LZMA_FILTER_LZMA1EXT, nullptr},
                           {LZMA_VLI_UNKNOWN, nullptr}};
  if (lzma_properties_decode(filters, nullptr, props, 5) != LZMA_OK) {
    return false;
  }

  lzma_options_lzma *options =
      static_cast<lzma_options_lzma *>(filters[0].options);
  options->ext_flags = LZMA_LZMA1EXT_ALLOW_EOPM;
  options->ext_size_low = static_cast<uint32_t>(dst_len);
  options->ext_size_high = static_cast<uint32_t>(uint64_t{dst_len} >> 32);

  size_t in_pos = 0;
  size_t out_pos = 0;
  const lzma_ret result = lzma_raw_buffer_decode(
      filters, nullptr, src, &in_pos, src_len, dst, &out_pos, dst_len);
  free(options);
  return result == LZMA_OK && out_pos == dst_len;
}

bool decode_chunk(const std::string_view &depot_key,
                  const std::string_view &encrypted, uint32_t crc,
                  uint32_t uncompressed, std::string &plain) {
  std::string data;
  if (!aes256_decrypt(depot_key,
                      reinterpret_cast<const uint8_t *>(encrypted.data()),
                      encrypted.size(), data) ||
      data.size() < 30) {
    return false;
  }

  const uint8_t *b = reinterpret_cast<const uint8_t *>(data.data());
  std::string out;
  if (b[0] == 'V' && b[1] == 'S' && b[2] == 'Z' && b[3] == 'a') {
    const int32_t size =
        *reinterpret_cast<const int32_t *>(data.data() + data.size() - 11);
    if (size <= 0)
      return false;
    out.resize(static_cast<size_t>(size));
    const size_t got =
        ZSTD_decompress(out.data(), out.size(), b + 8, data.size() - 8 - 15);
    if (ZSTD_isError(got) || got != out.size())
      return false;
  } else if (b[0] == 'V' && b[1] == 'Z' && b[2] == 'a') {
    const int32_t size =
        *reinterpret_cast<const int32_t *>(data.data() + data.size() - 6);
    if (size <= 0)
      return false;
    out.resize(static_cast<size_t>(size));
    if (!lzma_decode(b + 7, b + 12, data.size() - 12 - 10,
                     reinterpret_cast<uint8_t *>(out.data()), out.size()))
      return false;
  } else if (is_zip(b, data.size())) {
    out = unzip_first_entry(data);
    if (out.empty())
      return false;
  } else {
    return false;
  }

  if ((uncompressed && out.size() != uncompressed) ||
      (crc && adler32(1L, reinterpret_cast<const Bytef *>(out.data()),
                      static_cast<uInt>(out.size())) != crc)) {
    return false;
  }
  plain = std::move(out);
  return true;
}

struct chunk_info {
  std::string sha;
  uint32_t crc{};
  uint64_t offset{};
  uint32_t original{};
};

struct file_mapping {
  std::string filename;
  uint64_t size{};
  uint32_t flags{};
  std::vector<chunk_info> chunks;
};

bool parse_manifest(const std::string_view &blob,
                    const std::string_view &depot_key,
                    std::vector<file_mapping> &files) {
  const uint8_t *p = reinterpret_cast<const uint8_t *>(blob.data());
  const uint8_t *end = p + blob.size();
  std::string payload;
  bool encrypted_names = false;

  while (p + 8 <= end) {
    const uint32_t magic = rd_u32(p);
    if (magic == MANIFEST_END_MAGIC)
      break;
    const uint32_t len = rd_u32(p + 4);
    p += 8;
    if (p + len > end)
      return false;
    pb_in in{p, p + len};
    p += len;
    if (magic == MANIFEST_PAYLOAD_MAGIC) {
      payload = in.str();
    } else if (magic == MANIFEST_METADATA_MAGIC) {
      in.fields([&](uint32_t f, uint32_t wt) {
        if (f != 4 || wt != 0)
          return false;
        encrypted_names = in.var() != 0;
        return true;
      });
    } else if (magic != MANIFEST_SIGNATURE_MAGIC) {
      return false;
    }
  }
  if (payload.empty())
    return false;

  pb_in in = as_in(payload);
  in.fields([&](uint32_t f, uint32_t wt) {
    pb_in mapping;
    if (f != 1 || wt != 2 || !in.get_len(mapping))
      return false;
    file_mapping fm{};
    mapping.fields([&](uint32_t mf, uint32_t mwt) {
      if (mf == 1 && mwt == 2)
        fm.filename = mapping.read_bytes();
      else if (mf == 2 && mwt == 0)
        fm.size = mapping.var();
      else if (mf == 3 && mwt == 0)
        fm.flags = static_cast<uint32_t>(mapping.var());
      else if (mf == 6 && mwt == 2) {
        pb_in chunk;
        if (!mapping.get_len(chunk))
          return false;
        chunk_info c{};
        chunk.fields([&](uint32_t cf, uint32_t cwt) {
          if (cf == 1 && cwt == 2)
            c.sha = chunk.read_bytes();
          else if (cf == 2 && cwt == 0)
            c.crc = static_cast<uint32_t>(chunk.var());
          else if (cf == 3 && cwt == 0)
            c.offset = chunk.var();
          else if (cf == 4 && cwt == 0)
            c.original = static_cast<uint32_t>(chunk.var());
          else
            return false;
          return true;
        });
        fm.chunks.push_back(std::move(c));
      } else
        return false;
      return true;
    });
    files.push_back(std::move(fm));
    return true;
  });

  if (encrypted_names) {
    for (file_mapping &fm : files) {
      const std::string raw = utils::cryptography::base64::decode(fm.filename);
      std::string name;
      if (!aes256_decrypt(depot_key,
                          reinterpret_cast<const uint8_t *>(raw.data()),
                          raw.size(), name))
        return false;
      while (!name.empty() && name.back() == '\0')
        name.pop_back();
      std::replace(name.begin(), name.end(), '\\', '/');
      fm.filename = std::move(name);
    }
  }
  return true;
}

struct pubfile_info {
  uint32_t file_type{};
  uint64_t hcontent{};
  std::string file_url;
  std::string filename;
  std::vector<uint64_t> children;
};

struct steam_packet {
  uint32_t emsg{};
  int32_t session_id{};
  uint64_t steam_id{};
  uint64_t job_source{JOB_NONE};
  uint64_t job_target{JOB_NONE};
  int32_t eresult{2};
  std::string body;
};

size_t append_body(char *ptr, size_t size, size_t nmemb, void *userdata) {
  static_cast<std::string *>(userdata)->append(ptr, size * nmemb);
  return size * nmemb;
}

CURL *new_binary_session() {
  CURL *curl = curl_easy_init();
  if (!curl)
    return nullptr;
  curl_easy_setopt(curl, CURLOPT_USERAGENT, "Valve/Steam HTTP Client 1.0");
  curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(curl, CURLOPT_TIMEOUT, 60L);
  curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
  curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
  curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 16384L);
  return curl;
}

std::optional<std::string> get_binary(const std::string_view &url) {
  CURL *curl = new_binary_session();
  if (!curl)
    return {};
  std::string body;
  long status = 0;
  curl_easy_setopt(curl, CURLOPT_URL, url.data());
  curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, append_body);
  curl_easy_setopt(curl, CURLOPT_WRITEDATA, &body);
  curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "gzip,deflate");
  const bool ok =
      curl_easy_perform(curl) == CURLE_OK &&
      curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) == CURLE_OK &&
      status == 200 && !body.empty();
  curl_easy_cleanup(curl);
  return ok ? std::optional(std::move(body)) : std::nullopt;
}

class steam3 {
public:
  explicit steam3(const context &ctx) : ctx_(ctx) {}
  ~steam3() { close(); }

  bool connect() {
    std::vector<std::string> hosts;
    if (const std::optional<std::string> list =
            get_binary("https://api.steampowered.com/ISteamDirectory/"
                       "GetCMListForConnect/v1/?cellid=0")) {
      rapidjson::Document doc;
      if (!doc.Parse(list->c_str()).HasParseError() && doc.IsObject() &&
          doc.HasMember("response") &&
          doc["response"].HasMember("serverlist") &&
          doc["response"]["serverlist"].IsArray()) {
        for (const rapidjson::Document::Array::ValueType &entry :
             doc["response"]["serverlist"].GetArray()) {
          if (entry.IsObject() && entry.HasMember("type") &&
              entry["type"].IsString() &&
              std::string_view(entry["type"].GetString()) == "websockets" &&
              entry.HasMember("endpoint") && entry["endpoint"].IsString() &&
              !std::string_view(entry["endpoint"].GetString())
                   .starts_with("ext")) {
            hosts.emplace_back(entry["endpoint"].GetString());
          }
        }
      }
    }
    for (const char *fallback :
         {"cmp1-gru1.steamserver.net:27018", "cmp1-iad1.steamserver.net:27018",
          "cmp1-iad1.steamserver.net:443"}) {
      if (std::ranges::find(hosts, fallback) == hosts.end())
        hosts.emplace_back(fallback);
    }
    if (hosts.size() > 8)
      hosts.resize(8);

    for (const std::string &host : hosts) {
      if (ctx_.cancelled())
        return false;
      if (open(host) && logon())
        return true;
      close();
    }
    printf("[ Workshop ] Could not connect to Steam\n");
    return false;
  }

  bool get_details(uint64_t pubfile, pubfile_info &info) {
    std::string req;
    pb_fixed64(req, 1, pubfile);
    pb_uint(req, 4, 1);
    pb_uint(req, 14, game::APP_ID);
    steam_packet pkt{};
    if (!call("PublishedFile.GetDetails#1", req, pkt))
      return false;
    pb_in in = as_in(pkt.body);
    in.fields([&](uint32_t f, uint32_t wt) {
      pb_in details;
      if (f != 1 || wt != 2 || !in.get_len(details))
        return false;
      details.fields([&](uint32_t df, uint32_t dwt) {
        if (df == 7 && dwt == 2)
          info.filename = details.read_bytes();
        else if (df == 10 && dwt == 2)
          info.file_url = details.read_bytes();
        else if (df == 14 && dwt == 1)
          details.read_fixed64(info.hcontent);
        else if (df == 34 && dwt == 0)
          info.file_type = static_cast<uint32_t>(details.var());
        else if (df == 53 && dwt == 2) {
          pb_in child;
          if (!details.get_len(child))
            return false;
          child.fields([&](uint32_t cf, uint32_t cwt) {
            uint64_t id = 0;
            if (cf != 1 || !(cwt == 0 ? child.read_var(id)
                                      : cwt == 1 && child.read_fixed64(id)))
              return false;
            info.children.push_back(id);
            return true;
          });
        } else
          return false;
        return true;
      });
      return true;
    });
    return info.hcontent != 0 || !info.file_url.empty() ||
           !info.children.empty();
  }

  bool get_depot_key(uint32_t depot, std::string &key) {
    std::string body;
    pb_uint(body, 1, depot);
    pb_uint(body, 2, game::APP_ID);
    const uint64_t job = job_++;
    steam_packet pkt{};
    if (!send(EMSG_DEPOT_KEY, job, {}, body) ||
        !wait_job(job, EMSG_DEPOT_KEY_RESPONSE, pkt, 20s))
      return false;
    int32_t eresult = 2;
    pb_in in = as_in(pkt.body);
    in.fields([&](uint32_t f, uint32_t wt) {
      if (f == 1 && wt == 0)
        eresult = static_cast<int32_t>(in.var());
      else if (f == 3 && wt == 2)
        key = in.read_bytes();
      else
        return false;
      return true;
    });
    return eresult == 1 && key.size() == 32;
  }

  uint64_t get_manifest_code(uint32_t depot, uint64_t manifest) {
    std::string req;
    pb_uint(req, 1, game::APP_ID);
    pb_uint(req, 2, depot);
    pb_uint(req, 3, manifest);
    pb_bytes(req, 4, "public");
    steam_packet pkt{};
    uint64_t code = 0;
    if (call("ContentServerDirectory.GetManifestRequestCode#1", req, pkt)) {
      pb_in in = as_in(pkt.body);
      in.fields([&](uint32_t f, uint32_t wt) {
        if (f != 1 || wt != 0)
          return false;
        code = in.var();
        return true;
      });
    }
    return code;
  }

  std::string get_cdn_token(uint32_t depot, const std::string_view &host) {
    std::string req;
    pb_uint(req, 1, depot);
    pb_bytes(req, 2, host);
    pb_uint(req, 3, game::APP_ID);
    steam_packet pkt{};
    std::string token;
    if (call("ContentServerDirectory.GetCDNAuthToken#1", req, pkt)) {
      pb_in in = as_in(pkt.body);
      in.fields([&](uint32_t f, uint32_t wt) {
        if (f != 1 || wt != 2)
          return false;
        token = in.read_bytes();
        return true;
      });
    }
    return token;
  }

private:
  const context &ctx_;
  HINTERNET session_{};
  HINTERNET connection_{};
  HINTERNET socket_{};
  uint64_t steam_id_{ANON_STEAMID};
  int32_t session_id_{};
  uint64_t job_{1};
  int heartbeat_sec_{15};
  std::chrono::steady_clock::time_point last_beat_{};

  void close() {
    if (socket_) {
      WinHttpWebSocketClose(socket_, WINHTTP_WEB_SOCKET_SUCCESS_CLOSE_STATUS,
                            nullptr, 0);
      WinHttpCloseHandle(socket_);
    }
    if (connection_)
      WinHttpCloseHandle(connection_);
    if (session_)
      WinHttpCloseHandle(session_);
    socket_ = connection_ = session_ = nullptr;
  }

  bool open(const std::string_view &endpoint) {
    const size_t colon = endpoint.rfind(':');
    const std::string_view &host = endpoint.substr(0, colon);
    const INTERNET_PORT port = static_cast<INTERNET_PORT>(
        colon == std::string::npos
            ? 443
            : std::stoul(std::string(endpoint.substr(colon + 1))));
    const std::wstring whost(host.begin(), host.end());

    session_ = WinHttpOpen(L"Valve/Steam HTTP Client 1.0",
                           WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                           WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session_)
      return false;
    WinHttpSetTimeouts(session_, 4000, 8000, 8000, 8000);
    connection_ = WinHttpConnect(session_, whost.c_str(), port, 0);
    if (!connection_)
      return false;

    HINTERNET request = WinHttpOpenRequest(
        connection_, L"GET", L"/cmsocket/", nullptr, WINHTTP_NO_REFERER,
        WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE);
    if (!request)
      return false;
    if (WinHttpSetOption(request, WINHTTP_OPTION_UPGRADE_TO_WEB_SOCKET, nullptr,
                         0) &&
        WinHttpSendRequest(request, WINHTTP_NO_ADDITIONAL_HEADERS, 0, nullptr,
                           0, 0, 0) &&
        WinHttpReceiveResponse(request, nullptr)) {
      socket_ = WinHttpWebSocketCompleteUpgrade(request, 0);
    }
    WinHttpCloseHandle(request);
    if (!socket_)
      return false;

    std::string hello;
    pb_uint(hello, 1, PROTOCOL);
    return send(EMSG_HELLO, JOB_NONE, {}, hello);
  }

  bool send(uint32_t emsg, uint64_t job_source,
            const std::string_view &job_name, const std::string_view &body) {
    std::string header;
    pb_fixed64(header, 1, steam_id_);
    pb_uint(header, 2, static_cast<uint32_t>(session_id_));
    if (job_source != JOB_NONE)
      pb_fixed64(header, 10, job_source);
    if (!job_name.empty())
      pb_bytes(header, 12, job_name);

    std::string packet;
    wr_u32(packet, emsg | PROTO_MASK);
    wr_u32(packet, static_cast<uint32_t>(header.size()));
    packet += header;
    packet += body;
    return socket_ &&
           WinHttpWebSocketSend(
               socket_, WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE,
               packet.data(), static_cast<DWORD>(packet.size())) == NO_ERROR;
  }

  bool receive_frame(std::string &frame) {
    DWORD timeout = 1000;
    WinHttpSetOption(socket_, WINHTTP_OPTION_RECEIVE_TIMEOUT, &timeout,
                     sizeof(timeout));
    char buf[16384];
    for (;;) {
      DWORD got = 0;
      WINHTTP_WEB_SOCKET_BUFFER_TYPE type{};
      if (WinHttpWebSocketReceive(socket_, buf, sizeof(buf), &got, &type) !=
              NO_ERROR ||
          type == WINHTTP_WEB_SOCKET_CLOSE_BUFFER_TYPE)
        return !frame.empty();
      frame.append(buf, got);
      if (type == WINHTTP_WEB_SOCKET_BINARY_MESSAGE_BUFFER_TYPE ||
          type == WINHTTP_WEB_SOCKET_UTF8_MESSAGE_BUFFER_TYPE)
        return true;
    }
  }

  void dispatch(const uint8_t *data, size_t n, std::vector<steam_packet> &out) {
    if (n < 8 || (rd_u32(data) & PROTO_MASK) == 0)
      return;
    const uint32_t header_len = rd_u32(data + 4);
    if (8ull + header_len > n)
      return;

    steam_packet pkt{};
    pkt.emsg = rd_u32(data) & ~PROTO_MASK;
    pb_in header{data + 8, data + 8 + header_len};
    header.fields([&](uint32_t f, uint32_t wt) {
      if (f == 1 && wt == 1)
        return header.read_fixed64(pkt.steam_id);
      if (f == 2 && wt == 0)
        pkt.session_id = static_cast<int32_t>(header.var());
      else if (f == 10 && wt == 1)
        return header.read_fixed64(pkt.job_source);
      else if (f == 11 && wt == 1)
        return header.read_fixed64(pkt.job_target);
      else if (f == 13 && wt == 0)
        pkt.eresult = static_cast<int32_t>(header.var());
      else
        return false;
      return true;
    });
    pkt.body.assign(reinterpret_cast<const char *>(data + 8 + header_len),
                    n - 8 - header_len);

    if (pkt.emsg != EMSG_MULTI) {
      out.push_back(std::move(pkt));
      return;
    }

    uint64_t unzipped = 0;
    std::string inner;
    pb_in in = as_in(pkt.body);
    in.fields([&](uint32_t f, uint32_t wt) {
      if (f == 1 && wt == 0)
        unzipped = in.var();
      else if (f == 2 && wt == 2)
        inner = in.read_bytes();
      else
        return false;
      return true;
    });
    if (unzipped) {
      inner = inflate_window(reinterpret_cast<const uint8_t *>(inner.data()),
                             inner.size(), 16 + MAX_WBITS, 0);
    }
    const uint8_t *ip = reinterpret_cast<const uint8_t *>(inner.data());
    for (size_t off = 0; off + 4 <= inner.size();) {
      const uint32_t size = rd_u32(ip + off);
      off += 4;
      if (size == 0 || off + size > inner.size())
        break;
      dispatch(ip + off, size, out);
      off += size;
    }
  }

  bool wait_job(uint64_t job, uint32_t emsg, steam_packet &out,
                std::chrono::milliseconds timeout) {
    const std::chrono::steady_clock::time_point deadline =
        std::chrono::steady_clock::now() + timeout;
    while (std::chrono::steady_clock::now() < deadline && !ctx_.cancelled()) {
      if (std::chrono::steady_clock::now() - last_beat_ >
          std::chrono::seconds(heartbeat_sec_)) {
        last_beat_ = std::chrono::steady_clock::now();
        send(EMSG_HEARTBEAT, JOB_NONE, {}, {});
      }
      std::string frame;
      if (!receive_frame(frame))
        continue;
      std::vector<steam_packet> packets;
      dispatch(reinterpret_cast<const uint8_t *>(frame.data()), frame.size(),
               packets);
      for (auto &packet : packets) {
        if (packet.emsg == emsg &&
            (job == JOB_NONE || packet.job_target == job ||
             packet.job_source == job || emsg == EMSG_LOGON_RESPONSE)) {
          out = std::move(packet);
          return true;
        }
      }
    }
    return false;
  }

  bool logon() {
    std::string body;
    pb_uint(body, 1, PROTOCOL);
    pb_uint(body, 3, 0);
    pb_bytes(body, 6, "english");
    pb_uint(body, 7, EOS_WIN10);
    pb_bytes(body, 30, make_machine_id());
    pb_bytes(body, 80, "anonymous");
    const uint64_t job = job_++;
    steam_packet pkt{};
    if (!send(EMSG_LOGON, job, {}, body) ||
        !wait_job(job, EMSG_LOGON_RESPONSE, pkt, 15s))
      return false;

    int32_t eresult = 2;
    pb_in in = as_in(pkt.body);
    in.fields([&](uint32_t f, uint32_t wt) {
      if (f == 1 && wt == 0)
        eresult = static_cast<int32_t>(in.var());
      else if (f == 2 && wt == 0)
        heartbeat_sec_ = std::max(1, static_cast<int>(in.var()));
      else
        return false;
      return true;
    });
    if (eresult != 1) {
      printf("[ Workshop ] Anonymous Steam logon failed (%d)\n", eresult);
      return false;
    }
    session_id_ = pkt.session_id ? pkt.session_id : session_id_;
    steam_id_ = pkt.steam_id ? pkt.steam_id : steam_id_;
    last_beat_ = std::chrono::steady_clock::now();
    return true;
  }

  bool call(const std::string_view &name, const std::string_view &req,
            steam_packet &out) {
    const uint64_t job = job_++;
    return send(EMSG_SERVICE_METHOD_CALL, job, name, req) &&
           wait_job(job, EMSG_SERVICE_METHOD_RESPONSE, out, 20s) &&
           (out.eresult == 1 || !out.body.empty());
  }
};

std::vector<std::string> cdn_hosts() {
  std::vector<std::string> hosts;
  const std::optional<std::string> resp = utils::http::get_data(
      "https://api.steampowered.com/IContentServerDirectoryService/"
      "GetServersForSteamPipe/v1/?cell_id=0&max_servers=20",
      {}, {}, 2);
  rapidjson::Document doc;
  if (!resp || doc.Parse(resp->c_str()).HasParseError() || !doc.IsObject() ||
      !doc.HasMember("response") || !doc["response"].HasMember("servers") ||
      !doc["response"]["servers"].IsArray())
    return hosts;
  for (const rapidjson::Document::Array::ValueType &server :
       doc["response"]["servers"].GetArray()) {
    for (const char *key : {"vhost", "host"}) {
      if (server.IsObject() && server.HasMember(key) &&
          server[key].IsString()) {
        hosts.emplace_back(server[key].GetString());
        break;
      }
    }
  }
  return hosts;
}

std::string with_token(const std::string_view &url,
                       const std::string_view &token) {
  if (token.empty()) {
    return std::string(url);
  }
  const char token_param_sep = url.find('?') == std::string::npos ? '?' : '&';
  const std::string token_param = token.find('=') == std::string::npos
                                      ? "token=" + std::string(token)
                                      : std::string(token);
  return std::string(url) + token_param_sep + token_param;
}

bool is_safe_relative(const std::string_view &name) {
  if (name.empty() || name.size() > 240)
    return false;
  // Steam's lists use either slash. Each part also has to be a name that
  // Windows takes as it is, unlike "con" or one that ends with a dot.
  size_t start = 0;
  while (start <= name.size()) {
    const size_t end = std::min(name.find_first_of("/\\", start), name.size());
    if (!fastdl::is_safe_name(name.substr(start, end - start)))
      return false;
    start = end + 1;
  }
  return true;
}

struct chunk_transfer {
  std::string body;
  cdn_progress *progress{};
};

size_t receive_chunk(char *ptr, size_t size, size_t nmemb, void *userdata) {
  chunk_transfer *transfer = static_cast<chunk_transfer *>(userdata);
  transfer->body.append(ptr, size * nmemb);
  transfer->progress->received += size * nmemb;
  return size * nmemb;
}

bool fetch_chunk(CURL *curl, const context &ctx, const chunk_info &chunk,
                 const std::string_view &key,
                 const std::vector<std::string> &hosts, uint32_t depot,
                 const std::string_view &token, std::string &plain) {
  const std::string hex = to_hex(chunk.sha);
  for (int32_t attempt = 0; attempt < CHUNK_ATTEMPTS && !ctx.cancelled();
       ++attempt) {
    if (attempt > 0) {
      ctx.progress.retrying = true;
      std::this_thread::sleep_for(2s);
    }
    ctx.wait_while_paused();
    for (const std::string &host : hosts) {
      if (ctx.cancelled())
        return false;
      chunk_transfer transfer{{}, &ctx.progress};
      const std::string url = with_token(
          std::format("https://{}/depot/{}/chunk/{}", host, depot, hex), token);
      long status = 0;
      curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
      curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, receive_chunk);
      curl_easy_setopt(curl, CURLOPT_WRITEDATA, &transfer);
      if (curl_easy_perform(curl) == CURLE_OK &&
          curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status) ==
              CURLE_OK &&
          status == 200 &&
          decode_chunk(key, transfer.body, chunk.crc, chunk.original, plain) &&
          // A chunk is named after the SHA-1 of its content
          utils::cryptography::sha1::compute(plain) == chunk.sha) {
        return true;
      }
    }
  }
  return false;
}

// Makes room for a file that's filled in later, keeping what an earlier attempt
// wrote. "resumed" tells whether there was one.
bool reserve_file(const std::filesystem::path &path, const uint64_t size,
                  bool &resumed) {
  std::error_code ec;
  std::filesystem::create_directories(path.parent_path(), ec);
  HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE,
                            FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                            OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (file == INVALID_HANDLE_VALUE)
    return false;
  resumed = GetLastError() == ERROR_ALREADY_EXISTS;
  DWORD ignored = 0;
  DeviceIoControl(file, FSCTL_SET_SPARSE, nullptr, 0, nullptr, 0, &ignored,
                  nullptr);
  LARGE_INTEGER end{};
  end.QuadPart = static_cast<LONGLONG>(size);
  const bool reserved =
      SetFilePointerEx(file, end, nullptr, FILE_BEGIN) && SetEndOfFile(file);
  CloseHandle(file);
  return reserved;
}

struct chunk_task {
  const chunk_info *chunk{};
  const std::filesystem::path *path{};
  uint64_t file_size{};
  bool resumed{};
};

// Fills in chunks of any file. Keeps its connection and the last file open, as
// opening them again for every small file takes longer than the file itself.
class chunk_writer {
public:
  chunk_writer() : curl_(new_binary_session()) {}
  ~chunk_writer() {
    if (this->curl_)
      curl_easy_cleanup(this->curl_);
    this->close();
  }

  chunk_writer(chunk_writer &&) = delete;
  chunk_writer(const chunk_writer &) = delete;
  chunk_writer &operator=(chunk_writer &&) = delete;
  chunk_writer &operator=(const chunk_writer &) = delete;

  bool run(const context &ctx, const chunk_task &task,
           const std::string_view &key, const std::vector<std::string> &hosts,
           uint32_t depot, const std::string_view &token) {
    const chunk_info &chunk = *task.chunk;
    if (!this->curl_ || !this->open(*task.path))
      return false;
    if (task.resumed && this->is_written(chunk)) {
      ctx.progress.written += chunk.original;
      return true;
    }

    std::string plain;
    DWORD wrote = 0;
    if (!fetch_chunk(this->curl_, ctx, chunk, key, hosts, depot, token,
                     plain) ||
        chunk.offset + plain.size() > task.file_size ||
        !this->seek(chunk.offset) ||
        !WriteFile(this->file_, plain.data(), static_cast<DWORD>(plain.size()),
                   &wrote, nullptr) ||
        wrote != plain.size()) {
      return false;
    }
    ctx.progress.written += plain.size();
    return true;
  }

private:
  CURL *curl_{};
  HANDLE file_{INVALID_HANDLE_VALUE};
  std::filesystem::path path_;

  void close() {
    if (this->file_ != INVALID_HANDLE_VALUE)
      CloseHandle(this->file_);
    this->file_ = INVALID_HANDLE_VALUE;
  }

  bool open(const std::filesystem::path &path) {
    if (this->file_ != INVALID_HANDLE_VALUE && this->path_ == path)
      return true;
    this->close();
    this->file_ = CreateFileW(path.c_str(), GENERIC_READ | GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    this->path_ = path;
    return this->file_ != INVALID_HANDLE_VALUE;
  }

  bool seek(const uint64_t offset) {
    LARGE_INTEGER position{};
    position.QuadPart = static_cast<LONGLONG>(offset);
    return SetFilePointerEx(this->file_, position, nullptr, FILE_BEGIN);
  }

  // A chunk is named after the SHA-1 of its content
  bool is_written(const chunk_info &chunk) {
    std::string data(chunk.original, '\0');
    DWORD read = 0;
    return !data.empty() && this->seek(chunk.offset) &&
           ReadFile(this->file_, data.data(), static_cast<DWORD>(data.size()),
                    &read, nullptr) &&
           read == data.size() &&
           utils::cryptography::sha1::compute(data) == chunk.sha;
  }
};

bool write_files(const context &ctx, const std::vector<file_mapping> &files,
                 const std::filesystem::path &root, const std::string_view &key,
                 const std::vector<std::string> &hosts, uint32_t depot,
                 const std::string_view &token) {
  std::vector<std::filesystem::path> paths;
  paths.reserve(files.size());
  std::vector<chunk_task> tasks;
  for (const file_mapping &file : files) {
    if (!is_safe_relative(file.filename)) {
      printf("[ Workshop ] Rejected unsafe path %s\n", file.filename.c_str());
      return false;
    }
    const std::filesystem::path &path =
        paths.emplace_back(root / file.filename);
    if (file.flags & DIR_FLAG) {
      std::error_code ec;
      std::filesystem::create_directories(path, ec);
      if (ec)
        return false;
      continue;
    }
    bool resumed = false;
    if (!reserve_file(path, file.size, resumed)) {
      printf("[ Workshop ] Could not create %s\n", file.filename.c_str());
      return false;
    }
    ctx.expected.insert(comparable(path));
    for (const chunk_info &chunk : file.chunks)
      tasks.push_back({&chunk, &path, file.size, resumed});
  }

  std::atomic<size_t> next{0};
  std::atomic<bool> failed{false};
  std::vector<std::thread> workers;
  for (size_t i = 0; i < std::min<size_t>(tasks.size(), MAX_WORKERS); ++i) {
    workers.emplace_back([&] {
      try {
        chunk_writer writer;
        while (!failed && !ctx.cancelled()) {
          const size_t index = next++;
          if (index >= tasks.size())
            break;
          if (!writer.run(ctx, tasks[index], key, hosts, depot, token) &&
              !failed.exchange(true) && !ctx.cancelled()) {
            printf("[ Workshop ] Failed to download %s\n",
                   tasks[index].path->filename().string().c_str());
          }
        }
      } catch (const std::exception &ex) {
        printf("[ Workshop ] Steam download failed: %s\n", ex.what());
        failed = true;
      }
    });
  }
  for (auto &worker : workers)
    worker.join();
  return !failed && !ctx.cancelled();
}

// An earlier attempt may have been for another version of the item
void remove_leftovers(const context &ctx,
                      const std::filesystem::path &destination) {
  std::vector<std::filesystem::path> leftovers;
  std::error_code ec;
  for (std::filesystem::recursive_directory_iterator it(destination, ec), end;
       !ec && it != end; it.increment(ec)) {
    std::error_code file_ec;
    if (it->is_regular_file(file_ec) &&
        !ctx.expected.contains(comparable(it->path())))
      leftovers.push_back(it->path());
  }
  for (const std::filesystem::path &path : leftovers)
    std::filesystem::remove(path, ec);
}

std::string unwrap_manifest(std::string blob, const std::string_view &key) {
  const auto unzip = [](std::string &data) {
    if (is_zip(reinterpret_cast<const uint8_t *>(data.data()), data.size())) {
      std::string unzipped = unzip_first_entry(data);
      if (!unzipped.empty())
        data = std::move(unzipped);
    }
  };
  unzip(blob);
  std::string decrypted;
  if (blob.size() >= 4 &&
      rd_u32(reinterpret_cast<const uint8_t *>(blob.data())) !=
          MANIFEST_PAYLOAD_MAGIC &&
      aes256_decrypt(key, reinterpret_cast<const uint8_t *>(blob.data()),
                     blob.size(), decrypted)) {
    blob = std::move(decrypted);
    unzip(blob);
  }
  return blob;
}

bool download_content(steam3 &steam, const context &ctx, uint64_t hcontent,
                      const std::filesystem::path &destination) {
  std::string key;
  uint32_t depot = game::APP_ID;
  if (!steam.get_depot_key(depot, key) && !steam.get_depot_key(++depot, key)) {
    printf("[ Workshop ] Could not get the depot key\n");
    return false;
  }

  const uint64_t code = steam.get_manifest_code(depot, hcontent);
  const std::vector<std::string> hosts = cdn_hosts();
  if (hosts.empty()) {
    printf("[ Workshop ] No Steam content servers available\n");
    return false;
  }
  const std::string token = steam.get_cdn_token(depot, hosts.front());

  std::optional<std::string> manifest;
  for (const std::string &host : hosts) {
    if (ctx.cancelled())
      return false;
    std::string url = "https://" + host + "/depot/" + std::to_string(depot) +
                      "/manifest/" + std::to_string(hcontent) + "/5";
    if (code)
      url += "/" + std::to_string(code);
    manifest = get_binary(with_token(url, token));
    if (manifest && manifest->size() > 16)
      break;
    manifest.reset();
  }

  std::vector<file_mapping> files;
  if (!manifest ||
      !parse_manifest(unwrap_manifest(*manifest, key), key, files)) {
    printf("[ Workshop ] Could not read the workshop manifest\n");
    return false;
  }

  uint64_t total = 0;
  for (const file_mapping &file : files) {
    if (!(file.flags & DIR_FLAG))
      total += file.size;
  }
  ctx.progress.total += total;

  std::ranges::sort(files, [](const file_mapping &a, const file_mapping &b) {
    return a.chunks.size() > b.chunks.size();
  });
  return write_files(ctx, files, destination, key, hosts, depot, token);
}

// A collection can hold collections, also itself
bool download_pubfile(steam3 &steam, const context &ctx, uint64_t id,
                      const std::filesystem::path &destination,
                      std::unordered_set<uint64_t> &visited,
                      const int depth = 0) {
  if (depth > MAX_COLLECTION_DEPTH || visited.size() >= MAX_COLLECTION_ITEMS)
    return false;
  if (!visited.insert(id).second)
    return true;

  pubfile_info info{};
  if (!steam.get_details(id, info)) {
    printf("[ Workshop ] Item %llu has no downloadable content\n",
           static_cast<unsigned long long>(id));
    return false;
  }

  if (info.file_type == 2 && !info.children.empty()) {
    return std::ranges::all_of(info.children, [&](uint64_t child) {
      return download_pubfile(steam, ctx, child, destination, visited,
                              depth + 1);
    });
  }

  if (info.hcontent) {
    return download_content(steam, ctx, info.hcontent, destination);
  }

  std::string name =
      info.filename.empty() ? std::to_string(id) + ".bin" : info.filename;
  const std::optional<std::string> data = get_binary(info.file_url);
  if (!data || !is_safe_relative(name))
    return false;
  ctx.expected.insert(comparable(destination / name));
  return utils::io::write_file((destination / name).string(), *data);
}
} // namespace

bool download_from_steam(const std::string_view &workshop_id,
                         const std::filesystem::path &destination,
                         const download_job &job, cdn_progress &progress) {
  const uint64_t id = std::strtoull(workshop_id.data(), nullptr, 10);
  if (id) {
    try {
      std::unordered_set<std::wstring> expected;
      const context ctx{job, progress, expected};
      steam3 steam(ctx);
      std::unordered_set<uint64_t> visited;
      if (!steam.connect() ||
          !download_pubfile(steam, ctx, id, destination, visited))
        return false;
      remove_leftovers(ctx, destination);
      return true;
    } catch (const std::exception &ex) {
      printf("[ Workshop ] Steam download failed: %s\n", ex.what());
    }
  }

  return false;
}
} // namespace workshop
