#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include <utils/hook.hpp>

#include "currency.hpp"
#include "scheduler.hpp"

#include <game/utils.hpp>

// Loot, GobbleGums and store items the player has earned are kept locally, so
// the game's own inventory checks ask the currency component for them.
namespace loot {
namespace {
utils::hook::detour loot_getitemquantity_hook;
utils::hook::detour liveinventory_getitemquantity_hook;
utils::hook::detour liveinventory_areextraslotspurchased_hook;

int loot_getitemquantity_stub(const game::ControllerIndex_t controller_index,
                              const game::eModes mode, const int item_id) {
  if (mode == game::eModes::ZOMBIES) {
    const std::optional<uint32_t> quantity =
        currency::item_quantity(controller_index, item_id);
    if (quantity.has_value()) {
      return quantity.value();
    }
  }

  return loot_getitemquantity_hook.invoke<uint32_t>(controller_index, mode,
                                                    item_id);
}

uint32_t liveinventory_getitemquantity_stub(
    const game::ControllerIndex_t controller_index, const uint32_t item_id) {
  if (const auto quantity =
          currency::item_quantity(controller_index, item_id)) {
    return *quantity;
  }

  return liveinventory_getitemquantity_hook.invoke<int>(controller_index,
                                                        item_id);
}

bool liveinventory_areextraslotspurchased_stub(
    const game::ControllerIndex_t controller_index) {
  // Item id for extra CaC slots, bought from the store with local currency
  if (currency::item_quantity(controller_index, 99003).value_or(0)) {
    return true;
  }

  return liveinventory_areextraslotspurchased_hook.invoke<bool>(
      controller_index);
}
}; // namespace

struct component final : client_component {
  DEFINE_COMPONENT_NAME("loot");

  void post_unpack() override {
    loot_getitemquantity_hook.create(game::loot::Loot_GetItemQuantity.get(),
                                     loot_getitemquantity_stub);
    liveinventory_getitemquantity_hook.create(
        game::live::inventory::LiveInventory_GetItemQuantity.get(),
        liveinventory_getitemquantity_stub);
    liveinventory_areextraslotspurchased_hook.create(
        game::live::inventory::LiveInventory_AreExtraSlotsPurchased.get(),
        liveinventory_areextraslotspurchased_stub);

    // Blackjack needs a Mercenary Contract again for players whose config still
    // has the old unlock saved.
    scheduler::once([] { game::ui_enableAllHeroes->set(false); },
                    scheduler::pipeline::dvars_loaded);
  }
};
}; // namespace loot

REGISTER_COMPONENT(loot::component)
