#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include "scheduler.hpp"

#include <game/impl/db/db.hpp>
#include <game/impl/db/image_slots.hpp>

#include <utils/hook.hpp>

// When a part of an image has no data to stream, the game takes one off the
// image's part count, and tries again later. It never checks for zero, so the
// count wraps to 255. Releasing such an image then changes the ones after it
namespace image_parts {
namespace {
// mov rax, [rsi + 0x28]; mov rcx, rsi; dec byte [rax + 0xA0]
constexpr uintptr_t DECREMENT_CODE = 0x141CFE0F7;
constexpr std::array<uint8_t, 13> EXPECTED = {0x48, 0x8B, 0x46, 0x28, 0x48,
                                              0x8B, 0xCE, 0xFE, 0x88, 0xA0,
                                              0x00, 0x00, 0x00};
constexpr size_t DECREMENT_OFFSET = 7;
constexpr size_t DECREMENT_SIZE = 6;
static_assert(offsetof(game::gfx::GfxImage, streamedPartCount) == 0xA0);

std::atomic_uint32_t times_kept{};

void log(const std::string &text) {
  const std::unique_lock lock = game::db::xasset::pool::lock_asset_pools();
  game::db::xasset::pool::image_slots::log(text);
}

void checked_decrement(utils::hook::assembler &a) {
  const asmjit::Label is_zero = a.get().new_label();
  const asmjit::x86::Mem count = asmjit::x86::byte_ptr(asmjit::x86::rax, 0xA0);

  a.get().cmp(count, 0);
  a.get().je(is_zero);
  a.get().dec(count);
  a.get().ret();

  a.get().bind(is_zero);
  a.get().push(asmjit::x86::rax);
  a.get().mov(asmjit::x86::rax, reinterpret_cast<uint64_t>(&times_kept));
  a.get().lock().inc(asmjit::x86::dword_ptr(asmjit::x86::rax));
  a.get().pop(asmjit::x86::rax);
  a.get().ret();
}

void patch_decrement() {
  uint8_t *code = reinterpret_cast<uint8_t *>(game::relocate(DECREMENT_CODE));
  if (std::memcmp(code, EXPECTED.data(), EXPECTED.size()) != 0) {
    log("Part counts aren't protected: the game's code looks different");
    return;
  }
  uint8_t *decrement = code + DECREMENT_OFFSET;
  utils::hook::call(decrement, utils::hook::assemble(checked_decrement));
  utils::hook::nop(decrement + 5, DECREMENT_SIZE - 5);
  log("Part counts are protected");
}

void report() {
  static uint32_t reported = 0;
  const uint32_t times = times_kept;
  if (times != reported) {
    log(std::format("Kept a part count from going below zero, {} times so far",
                    times));
    reported = times;
  }
}
} // namespace

class component final : public client_component {
  DEFINE_COMPONENT_NAME("image_parts");

public:
  void post_unpack() override {
    patch_decrement();
    scheduler::loop(report, scheduler::pipeline::async, 5s);
  }
};
} // namespace image_parts

REGISTER_COMPONENT(image_parts::component)
