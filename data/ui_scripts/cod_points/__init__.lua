-- COD Points were only sold for real money, so nothing here can sell them. Hide every "Purchase COD Points" prompt and
-- button, the store, and Liquid Divinium's purchase, which costs COD Points. Points a player already has can still be
-- spent in the Black Market, the GobbleGum menus and on class slots.

if not CoD.Menu or not DataSourceHelpers or type(OpenCodPointsStore) ~= "function" then
  return
end

-- The key still reaches the menu when its prompt is hidden, so the store itself has to stay closed too
OpenCodPointsStore = function() end
OpenOutfitStore = function() end

local STORE_PROMPTS = {
  MPUI_PURCHASE_CODPOINTS = true,
  MENU_VIEW_STORE_OUTFITS = true,
}

-- Menus set a prompt's label from the function that decides whether to show it
local isStorePrompt = false
local setButtonLabel = CoD.Menu.SetButtonLabel
CoD.Menu.SetButtonLabel = function(menu, button, label)
  isStorePrompt = STORE_PROMPTS[label]
  return setButtonLabel(menu, button, label)
end

local updateButtonShownState = CoD.Menu.UpdateButtonShownState
CoD.Menu.UpdateButtonShownState = function(element, menu, controller, button)
  isStorePrompt = false
  updateButtonShownState(element, menu, controller, button)
  if isStorePrompt then
    isStorePrompt = false
    menu:SetButtonPromptState(button, Enum.LUIButtonPromptStates.FLAG_HIDE_PROMPTS)
  end
end

-- "You can't afford this" popups build their buttons with ListSetup each time they open
local PURCHASE_BUTTONS = {
  MPUI_PURCHASE_CODPOINTS_CAPS = true,
  MENU_TRADE_FOR_DIVINIUM_CAPS = true,
}

local function withoutPurchaseButton(items)
  local kept = {}
  local wasSelected = false
  for _, item in ipairs(items) do
    if item.models and PURCHASE_BUTTONS[item.models.displayText] then
      wasSelected = wasSelected or (item.properties and item.properties.selectIndex)
    else
      table.insert(kept, item)
    end
  end
  if wasSelected and kept[1] and kept[1].properties then
    kept[1].properties.selectIndex = true
  end
  return kept
end

local listSetup = DataSourceHelpers.ListSetup
DataSourceHelpers.ListSetup = function(name, getItems, ...)
  return listSetup(name, function(...)
    return withoutPurchaseButton(getItems(...))
  end, ...)
end

if Engine.GetCurrentMap() ~= "core_frontend" then
  return
end

require("ui.uieditor.menus.ZM.MegaChewFactory")
require("ui.uieditor.widgets.StartMenu.StartMenu_Media")

if CoD.LobbyButtons then
  CoD.LobbyButtons.STEAM_STORE.defaultState = CoD.LobbyButtons.HIDDEN
end

-- The store tile in the start menu's Media tab
local createMediaTab = CoD.StartMenu_Media.new
CoD.StartMenu_Media.new = function(menu, controller)
  local tab = createMediaTab(menu, controller)
  if tab.Store then
    tab.MyShowcase.navigation.down = nil
    tab.Recent.navigation.right = tab.MyShowcase
    tab.Store:setAlpha(0)
    tab.Store:setHandleMouse(false)
    tab.Store:makeNotFocusable()
  end
  return tab
end

-- "Buy Liquid Divinium" in Dr. Monty's Factory, and the key that opens the same popup
local createFactory = LUI.createMenu.MegaChewFactory
LUI.createMenu.MegaChewFactory = function(controller)
  local menu = createFactory(controller)
  local buyButton = menu.MegaChewFactoryBuyDivinium0
  if buyButton then
    buyButton:setAlpha(0)
    buyButton.clickButton:setHandleMouse(false)
    menu.buttonFunctions[Enum.LUIButton.LUI_KEY_XBY_PSTRIANGLE] = function() end
  end
  return menu
end
