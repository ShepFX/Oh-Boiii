#include <std_include.hpp>

#include "image_slots.hpp"

#include <chrono>
#include <filesystem>

#include <utils/io.hpp>

namespace game::db::xasset::pool::image_slots {
namespace {
constexpr uint32_t MAX_PARTS =
    std::extent_v<decltype(gfx::GfxImage::streamedParts)>;
constexpr uint32_t MAX_SLOTS_LOGGED = 40;
constexpr uint32_t MAX_LINES_LOGGED = 500;
constexpr uintmax_t MAX_LOG_SIZE = 1024 * 1024;
constexpr const char *LOG_FILE = "boiii_players/user/image-slots.log";

// By slot number, true for a free one. Empty until the pool has been read
std::vector<bool> free_slots;
uint32_t free_count = 0;

TypedXAssetPool<gfx::GfxImage> &image_pool() {
  return s_assetPools->typed.image;
}

std::optional<uint32_t> find_slot(const void *slot) {
  const uintptr_t base = reinterpret_cast<uintptr_t>(image_pool().pool);
  const uintptr_t address = reinterpret_cast<uintptr_t>(slot);
  if (address < base || (address - base) % sizeof(gfx::GfxImage) != 0) {
    return std::nullopt;
  }
  const uintptr_t index = (address - base) / sizeof(gfx::GfxImage);
  if (index >= free_slots.size()) {
    return std::nullopt;
  }
  return static_cast<uint32_t>(index);
}

bool is_free(const void *slot) {
  const std::optional<uint32_t> index = find_slot(slot);
  return index && free_slots[*index];
}

std::string read_name(const gfx::GfxImage &image) {
  if (!game::readable_ptr(image.name)) {
    return "?";
  }
  return std::string(image.name, strnlen(image.name, 96));
}

std::string describe(const uint32_t index) {
  const gfx::GfxImage &image = image_pool().pool[index];
  uint64_t start = 0;
  std::memcpy(&start, &image, sizeof(start));
  return std::format("slot {} ({}): parts {}, streaming {}, starts with "
                     "0x{:X}, name {}",
                     index, free_slots[index] ? "free" : "in use",
                     image.streamedPartCount, image.streaming ? "yes" : "no",
                     start, read_name(image));
}

// A free slot starts with the next one's address, or null for the last. An
// image has at most four parts
bool looks_damaged(const uint32_t index) {
  const gfx::GfxImage &image = image_pool().pool[index];
  if (image.streamedPartCount > MAX_PARTS) {
    return true;
  }
  if (!free_slots[index]) {
    return false;
  }
  const AssetLink *next = reinterpret_cast<const AssetLink *>(&image)->next;
  return next != nullptr && !find_slot(next);
}

void log_damage(const std::string &what, const std::optional<uint32_t> around) {
  log(std::format("{}. {} of {} slots are free", what, free_count,
                  free_slots.size()));
  if (around) {
    const uint32_t first = *around < 13 ? 0 : *around - 13;
    const uint32_t last = std::min<uint32_t>(
        *around + 2, static_cast<uint32_t>(free_slots.size()) - 1);
    for (uint32_t index = first; index <= last; ++index) {
      log("  near: " + describe(index));
    }
  }
  uint32_t found = 0;
  for (uint32_t index = 0; index < free_slots.size(); ++index) {
    if (looks_damaged(index) && ++found <= MAX_SLOTS_LOGGED) {
      log("  damaged: " + describe(index));
    }
  }
  log(std::format("  {} damaged slots in all", found));
}

void rebuild_list() {
  AssetLink *head = nullptr;
  for (size_t index = free_slots.size(); index-- > 0;) {
    if (free_slots[index]) {
      AssetLink *slot =
          reinterpret_cast<AssetLink *>(&image_pool().pool[index]);
      slot->next = head;
      head = slot;
    }
  }
  image_pool().freeHead = head;
  log("  List put right");
}
} // namespace

void log(const std::string &text) {
  // Kept over a restart, as that's often what follows the damage. Not printed:
  // the game's console can't be used yet when the client is setting up
  static uint32_t lines = 0;
  if (++lines > MAX_LINES_LOGGED) {
    return;
  }
  const std::string line =
      std::format("{:%F %T} {}\n",
                  std::chrono::floor<std::chrono::milliseconds>(
                      std::chrono::system_clock::now()),
                  text);
  std::error_code error;
  const bool append =
      std::filesystem::file_size(LOG_FILE, error) < MAX_LOG_SIZE && !error;
  utils::io::write_file(LOG_FILE, line, append);
}

void track() {
  const TypedXAssetPool<gfx::GfxImage> &pool = image_pool();
  free_slots.clear();
  free_count = 0;
  if (!nonnull(pool.pool) || pool.itemSize != sizeof(gfx::GfxImage) ||
      pool.itemCount <= 0) {
    log(std::format("Not checking: pool {}, {} slots of {} bytes",
                    static_cast<const void *>(pool.pool), pool.itemCount,
                    pool.itemSize));
    return;
  }

  free_slots.resize(pool.itemCount);
  for (const AssetLink *slot = pool.freeHead; slot != nullptr;
       slot = slot->next) {
    const std::optional<uint32_t> index = find_slot(slot);
    if (!index || free_slots[*index]) {
      log("Not checking: the list was already damaged at the start");
      free_slots.clear();
      free_count = 0;
      return;
    }
    free_slots[*index] = true;
    ++free_count;
  }
}

void *take() {
  TypedXAssetPool<gfx::GfxImage> &pool = image_pool();
  AssetLink *slot = pool.freeHead;
  if (free_slots.empty()) {
    if (nonnull(slot)) {
      ++pool.itemAllocCount;
      pool.freeHead = slot->next;
      return slot;
    }
    return nullptr;
  }

  if (slot != nullptr && !is_free(slot)) {
    log_damage(std::format("The next slot, {}, isn't a free one",
                           static_cast<void *>(slot)),
               find_slot(slot));
    rebuild_list();
    slot = pool.freeHead;
  }
  if (slot == nullptr) {
    return nullptr;
  }

  const uint32_t index = *find_slot(slot);
  const bool damaged = slot->next != nullptr && !is_free(slot->next);
  if (damaged) {
    log_damage(std::format("Slot {} leads to {}, which isn't a free one", index,
                           static_cast<void *>(slot->next)),
               index);
  }
  free_slots[index] = false;
  --free_count;
  ++pool.itemAllocCount;
  if (damaged) {
    rebuild_list();
  } else {
    pool.freeHead = slot->next;
  }
  return slot;
}

bool give_back(const void *slot) {
  if (free_slots.empty()) {
    return true;
  }
  const std::optional<uint32_t> index = find_slot(slot);
  if (!index) {
    log(std::format("Refused {}, which isn't a slot", slot));
    return false;
  }
  if (free_slots[*index]) {
    log_damage(std::format("Slot {} was given back twice", *index), index);
    return false;
  }
  if (image_pool().pool[*index].streamedPartCount > MAX_PARTS) {
    log("Given back with too many parts: " + describe(*index));
  }
  free_slots[*index] = true;
  ++free_count;
  return true;
}

void check(const std::string &when) {
  if (free_slots.empty()) {
    return;
  }
  uint32_t count = 0;
  std::optional<uint32_t> last;
  const AssetLink *slot = image_pool().freeHead;
  while (slot != nullptr && is_free(slot) && count < free_count) {
    last = find_slot(slot);
    ++count;
    slot = slot->next;
  }
  if (slot == nullptr && count == free_count) {
    return;
  }
  log_damage(std::format("{}: the list breaks after {} slots, at {}", when,
                         count, static_cast<const void *>(slot)),
             last);
  rebuild_list();
}
} // namespace game::db::xasset::pool::image_slots
