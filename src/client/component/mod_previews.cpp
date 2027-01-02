#include <std_include.hpp>

#include "launcher/launcher.hpp"
#include "mod_previews.hpp"
#include "scheduler.hpp"

#include <component/downloads_ui.hpp>
#include <component/lua/lua_state.hpp>
#include <component/workshop/workshop.hpp>

#include <loader/component_loader.hpp>

#include <utils/http.hpp>
#include <utils/image.hpp>
#include <utils/io.hpp>

#include <condition_variable>
#include <deque>

#include <game/impl/ugc/ugc.hpp>

#pragma warning(push)
#pragma warning(disable : 4996)
#define STB_IMAGE_RESIZE_IMPLEMENTATION
#define STB_IMAGE_WRITE_IMPLEMENTATION
#include <stb_image_resize2.h>
#include <stb_image_write.h>
#pragma warning(pop)

namespace mod_previews {
namespace {
using namespace game::lua;
using namespace game::lua::hks;
using game::db::xasset::XAssetType;

constexpr std::string_view IMAGE_PREFIX = "mod_preview_";
constexpr int32_t PREVIEW_WIDTH = 640;

enum class preview_state { downloading, downloaded, ready, missing };

struct preview {
  preview_state state = preview_state::downloading;
  std::string image_name;
  float aspect = 1.0f;
  game::gfx::GfxImage *image = nullptr;
};

std::mutex previews_mutex;

struct request {
  std::string ugc_name;
  std::filesystem::path folder;
};
constexpr size_t MAX_WORKERS = 2;
// Scripts can ask for any name, and each one stays until the game closes
constexpr size_t MAX_PREVIEWS = 4096;
std::condition_variable request_added;
std::deque<request> requests;
size_t workers = 0;
typedef std::unordered_map<std::string, std::unique_ptr<preview>> previewMap_t;
previewMap_t previews;

std::filesystem::path cached_preview_path(const std::string &ugc_name) {
  return game::get_appdata_path() / "cache" / "mod_previews" /
         (ugc_name + ".png");
}

// Workshop items keep their preview next to the zone folder, under any of
// these names
std::optional<std::string>
read_local_preview(const std::filesystem::path &folder) {
  std::error_code ec;
  for (const std::filesystem::path &dir : {folder, folder / "zone"}) {
    for (const char *name :
         {"previewimage.png", "previewimage.jpg", "previewimage.jpeg"}) {
      std::string data;
      if (std::filesystem::is_regular_file(dir / name, ec) &&
          utils::io::read_file(dir / name, &data)) {
        return data;
      }
    }
  }
  return std::nullopt;
}

std::optional<std::string>
fetch_preview_data(const std::string &ugc_name,
                   const std::filesystem::path &folder) {
  for (const std::filesystem::path &dir :
       {folder, game::get_game_path() / "mods" / ugc_name,
        game::get_game_path() / "usermaps" / ugc_name,
        workshop::server_downloads_folder(game::ZoneType::MOD) / ugc_name,
        workshop::server_downloads_folder(game::ZoneType::USERMAP) /
            ugc_name}) {
    if (dir.empty()) {
      continue;
    }
    if (std::optional<std::string> data = read_local_preview(dir)) {
      return data;
    }
  }
  if (!ugc_name.empty() && std::ranges::all_of(ugc_name, ::isdigit)) {
    const std::string url = launcher::get_steam_workshop_preview_url(ugc_name);
    if (!url.empty()) {
      return utils::http::get_data(url);
    }
  }
  return std::nullopt;
}

bool cache_preview(const std::string &ugc_name,
                   const std::filesystem::path &folder,
                   const std::filesystem::path &path) {
  const std::optional<std::string> data = fetch_preview_data(ugc_name, folder);
  if (data) {
    try {
      const utils::image::image decoded = utils::image::load_image(*data);
      const int32_t width = static_cast<int32_t>(decoded.width);
      const int32_t height = static_cast<int32_t>(decoded.height);
      const int32_t scaled_width = std::min(width, PREVIEW_WIDTH);
      const int32_t scaled_height = std::max(1, height * scaled_width / width);
      std::string scaled(static_cast<size_t>(scaled_width) * scaled_height * 4,
                         '\0');
      if (stbir_resize_uint8_srgb(
              reinterpret_cast<const uint8_t *>(decoded.data.data()), width,
              height, 0, reinterpret_cast<uint8_t *>(scaled.data()),
              scaled_width, scaled_height, 0, STBIR_RGBA)) {
        std::filesystem::create_directories(path.parent_path());
        return stbi_write_png(path.string().c_str(), scaled_width,
                              scaled_height, 4, scaled.data(),
                              scaled_width * 4) != 0;
      }
    } catch (const std::exception &) {
    }
  }

  return false;
}

// Width over height, from the start of a PNG file
float read_aspect(const std::filesystem::path &path) {
  std::ifstream file(path, std::ios::binary);
  std::array<uint8_t, 24> header{};
  if (!file.read(reinterpret_cast<char *>(header.data()), header.size())) {
    return 1.0f;
  }
  const auto read_size = [&](const size_t at) {
    return static_cast<uint32_t>(header[at] << 24 | header[at + 1] << 16 |
                                 header[at + 2] << 8 | header[at + 3]);
  };
  const uint32_t width = read_size(16);
  const uint32_t height = read_size(20);
  return width && height
             ? static_cast<float>(width) / static_cast<float>(height)
             : 1.0f;
}

void work() {
  while (true) {
    request next;
    {
      std::unique_lock lock(previews_mutex);
      request_added.wait(lock, [] { return !requests.empty(); });
      next = std::move(requests.front());
      requests.pop_front();
    }

    bool cached = false;
    float aspect = 1.0f;
    try {
      const std::filesystem::path path = cached_preview_path(next.ugc_name);
      cached = std::filesystem::exists(path) ||
               cache_preview(next.ugc_name, next.folder, path);
      if (cached) {
        aspect = read_aspect(path);
      }
    } catch (const std::exception &) {
      // Shown without a picture
    }
    const std::scoped_lock lock(previews_mutex);
    preview &entry = *previews[next.ugc_name];
    entry.aspect = aspect;
    entry.state = cached ? preview_state::downloaded : preview_state::missing;
  }
}

// Needs the lock on previews_mutex. The name becomes part of file paths, so
// there is no preview for one that isn't safe for that.
preview *request_download(const std::string &ugc_name,
                          const std::filesystem::path &folder = {}) {
  const previewMap_t::iterator known = previews.find(ugc_name);
  if (known != previews.end()) {
    return known->second.get();
  }
  if (previews.size() >= MAX_PREVIEWS || !workshop::is_safe_id(ugc_name)) {
    return nullptr;
  }
  std::unique_ptr<preview> &entry = previews[ugc_name];
  if (!entry) {
    entry = std::make_unique<preview>();
    entry->image_name = std::string(IMAGE_PREFIX) + ugc_name;
    // Not on the async pipeline: these downloads would block the server list
    requests.push_back({ugc_name, folder});
    if (workers < MAX_WORKERS) {
      ++workers;
      std::thread(work).detach();
    }
    request_added.notify_one();
  }
  return entry.get();
}

void load_texture(const std::string &ugc_name, preview &entry) {
  const game::gfx::GfxImage *base =
      game::db::xasset::DB_FindXAssetHeader(XAssetType::IMAGE,
                                            "img_t7_mod_preview", false, 0)
          .image;
  if (base) {
    const game::gfx::GfxTexture texture = game::gfx::Gfx_LoadTextureFromPng(
        cached_preview_path(ugc_name).string().c_str());
    if (texture.basemap) {
      entry.image = static_cast<game::gfx::GfxImage *>(
          game::db::xasset::pool::DB_AssetPoolAlloc(XAssetType::IMAGE));
    }
    if (entry.image) {
      *entry.image = *base;
      entry.image->texture = texture;
      entry.image->name = entry.image_name.c_str();
      entry.state = preview_state::ready;
    } else {
      entry.state = preview_state::missing;
    }
  }
}

std::filesystem::path item_folder(const game::ugc::UGCItem &item) {
  std::filesystem::path folder = std::string_view(item.absolutePathZoneFiles);
  if (folder.filename() == "zone") {
    folder = folder.parent_path();
  }
  return folder;
}

// Maps too, so the workshop menu can show every installed item instantly
void request_installed_items() {
  if (!game::com::Com_IsRunningUILevel()) {
    return;
  }
  std::scoped_lock lock(previews_mutex);
  const auto request_new = [](const game::ugc::UGCItem &item) {
    if (!previews.contains(item.publisherId)) {
      request_download(item.publisherId, item_folder(item));
    }
  };
  for (const game::ugc::UGCItem &item : game::ugc::modsPool.iter()) {
    request_new(item);
  }
  for (const game::ugc::UGCItem &item : game::ugc::usermapsPool.iter()) {
    request_new(item);
  }
}

// The image's name and its width over its height, once it's there
luaReturnCount_e get_preview_image(lua_State *luaVM) {
  const char *ugc_name = lua_tostring(luaVM, 1);
  if (ugc_name && ugc_name[0]) {
    std::scoped_lock lock(previews_mutex);
    preview *entry = request_download(ugc_name);
    if (entry && entry->state == preview_state::downloaded) {
      load_texture(ugc_name, *entry);
    }
    if (entry && entry->state == preview_state::ready) {
      lua_pushstring(luaVM, entry->image_name);
      lua_pushnumber(luaVM, entry->aspect);
      return luaReturnCount_e::TWO;
    }
  }

  lua_pushnil(luaVM);
  return luaReturnCount_e::ONE;
}

luaReturnCount_e delete_mod(lua_State *luaVM) {
  const char *ugc_name = lua_tostring(luaVM, 1);
  std::string error = "This mod could not be found.";
  if (game::ugc::UGC_ActiveMod_Loaded() || game::com::Com_IsInGame()) {
    error = "Unload mods before deleting one.";
  } else if (ugc_name) {
    const game::ugc::OptionalUGCItemRef mod =
        game::ugc::UGC_GetModByPublisherId(ugc_name);
    if (mod.has_value()) {
      if (std::string_view(mod->get().publisherId) == ugc_name) {
        std::filesystem::path folder =
            std::string_view(mod->get().absolutePathZoneFiles);
        if (folder.filename() == "zone") {
          folder = folder.parent_path();
        }
        // Any script can get here, so the player has the last word
        if (!downloads_ui::ask_now(
                "Delete mod?",
                std::format("Delete the mod \"{}\" from your PC?\n\n{}",
                            downloads_ui::shown_name(
                                std::string_view(mod->get().title)),
                            folder.string()))) {
          lua_pushboolean(luaVM, hfalse);
          return luaReturnCount_e::ONE;
        }
        if (launcher::workshop_remove_by_path(folder, error)) {
          lua_pushnil(luaVM);
          return luaReturnCount_e::ONE;
        }
      }
    } else {
      error = "Mod could not be found.";
    }
  }
  lua_pushstring(luaVM, error);
  return luaReturnCount_e::ONE;
}

} // namespace

game::gfx::GfxImage *find_image(const char *name) {
  if (name && std::string_view(name).starts_with(IMAGE_PREFIX)) {
    std::scoped_lock lock(previews_mutex);
    const previewMap_t::iterator entry = previews.find(
        std::string(std::string_view(name).substr(IMAGE_PREFIX.size())));
    if (entry != previews.end() &&
        entry->second->state == preview_state::ready) {
      return entry->second->image;
    }
  }
  return nullptr;
}

class component final : public client_component {
  DEFINE_COMPONENT_NAME("mod_previews");

public:
  void post_unpack() override {
    static constexpr const luaL_Reg ModsMenuLibrary[] = {
        lua_state::luaL_LoggedReg<"ModsMenu", "GetPreview",
                                  get_preview_image>(),
        lua_state::luaL_LoggedReg<"ModsMenu", "Delete", delete_mod>(),
        {nullptr, nullptr},
    };
    lua_state::register_library("ModsMenu", ModsMenuLibrary);
    scheduler::loop(request_installed_items, scheduler::pipeline::main, 1s);
  }
};
} // namespace mod_previews

REGISTER_COMPONENT(mod_previews::component)
