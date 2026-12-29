-- COD Points were only sold for real money, so nothing here can sell them. Hide every "Purchase COD Points" prompt,
-- button and store tab, and Liquid Divinium's, which costs COD Points. Points a player already has can still be spent
-- on everything else.

if not CoD.Menu or not DataSourceHelpers or type(OpenCodPointsStore) ~= "function" then
  return
end

-- The key still reaches the menu when its prompt is hidden, so the store itself has to stay closed too
OpenCodPointsStore = function() end

-- Menus set a prompt's label from the function that decides whether to show it
local isPurchasePrompt = false
local setButtonLabel = CoD.Menu.SetButtonLabel
CoD.Menu.SetButtonLabel = function(menu, button, label)
  isPurchasePrompt = label == "MPUI_PURCHASE_CODPOINTS"
  return setButtonLabel(menu, button, label)
end

local updateButtonShownState = CoD.Menu.UpdateButtonShownState
CoD.Menu.UpdateButtonShownState = function(element, menu, controller, button)
  isPurchasePrompt = false
  updateButtonShownState(element, menu, controller, button)
  if isPurchasePrompt then
    isPurchasePrompt = false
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

if Engine.GetStoreCategories then
  local getStoreCategories = Engine.GetStoreCategories
  Engine.GetStoreCategories = function(...)
    local categories = getStoreCategories(...)
    for _, category in ipairs(categories) do
      if category.category == "CODPOINTS" then
        category.visibility = false
      end
    end
    return categories
  end
end

if Engine.GetCurrentMap() ~= "core_frontend" then
  return
end

require("ui.uieditor.menus.ZM.MegaChewFactory")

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
