-- Asks for a player name the first time the game starts without one

if Engine.GetCurrentMap() ~= "core_frontend" or type(game.getsuggestedname) ~= "function" then
  return
end

local suggestedName = game.getsuggestedname()
if suggestedName == "" then
  return
end

local OVERLAY = "ChoosePlayerName"
local POLL_MS = 250
local KEYBOARD_TYPE = "KEYBOARD_TYPE_SERVER_FILTER_KEYWORDS"

local controller = Engine.GetPrimaryController()
-- The menus are on the first one. The others are for players in a match.
local ROOT_NAMES = { "UIRootFull", "UIRoot" .. controller }

-- The lobby, once nothing else is in front of it
local function findLobby()
  for _, name in ipairs(ROOT_NAMES) do
    local root = LUI.roots[name]
    local child = root and root:getFirstChild()
    while child do
      if child.menuName == "Lobby" and not child.occludedBy then
        return child
      end
      child = child:getNextSibling()
    end
  end
  return nil
end

local function openKeyboard(lobby, controller)
  local waiting = true
  local previousHandler = lobby.m_eventHandlers and lobby.m_eventHandlers.ui_keyboard_input
  lobby:registerEventHandler("ui_keyboard_input", function(element, event)
    if waiting and event.type == Enum.KeyboardType[KEYBOARD_TYPE] then
      waiting = false
      game.chooseplayername(event.input or "")
      return true
    end
    if previousHandler then
      return previousHandler(element, event)
    end
    return false
  end)

  Engine.SetDvar("ui_keyboard_dvar_edit", suggestedName)
  Engine.SetDvar("ui_keyboardtitle", "PLAYER NAME")
  ShowKeyboard(lobby, lobby, controller, KEYBOARD_TYPE)
end

local function openPrompt(lobby, controller)
  CoD.OverlayUtility.AddSystemOverlay(OVERLAY, {
    menuName = "SystemOverlay_Compact",
    title = "CHOOSE YOUR NAME",
    description = "Other players will see you as "
      .. suggestedName
      .. ". Keep that name, or type your own. You can change it later in the launcher.",
    categoryType = CoD.OverlayUtility.OverlayTypes.GenericMessage,
    [CoD.OverlayUtility.GoBackPropertyName] = CoD.OverlayUtility.DefaultGoBack,
    listDatasource = function()
      DataSources.ChoosePlayerNameList = DataSourceHelpers.ListSetup("ChoosePlayerNameList", function()
        return {
          {
            models = { displayText = "TYPE A NAME" },
            properties = {
              selectIndex = true,
              action = function(_, _, actionController, _, overlay)
                GoBack(overlay, actionController)
                openKeyboard(lobby, actionController)
              end,
            },
          },
          {
            models = { displayText = "KEEP " .. suggestedName },
            properties = {
              selectIndex = false,
              action = function(_, _, actionController, _, overlay)
                GoBack(overlay, actionController)
              end,
            },
          },
        }
      end, true)
      return "ChoosePlayerNameList"
    end,
  })

  local overlay = CoD.OverlayUtility.CreateOverlay(controller, lobby, OVERLAY)
  if type(overlay) ~= "table" or type(overlay.close) ~= "function" then
    return
  end
  -- However it's closed, the suggested name stands until another one is typed,
  -- and the question isn't asked again
  LUI.OverrideFunction_CallOriginalSecond(overlay, "close", function()
    game.chooseplayername(suggestedName)
  end)
end

local asked = false

local function startTimer(root)
  if root.playerNameTimer then
    root.playerNameTimer:close()
  end
  root.playerNameTimer = LUI.UITimer.newElementTimer(POLL_MS, false, function()
    if asked then
      root.playerNameTimer:close()
      return
    end
    local lobby = findLobby()
    if not lobby then
      return
    end
    asked = true
    root.playerNameTimer:close()
    local ok, err = pcall(openPrompt, lobby, controller)
    if not ok then
      Engine.PrintInfo(Enum.consoleLabel.LABEL_DEFAULT, "Could not ask for a name: " .. tostring(err) .. "\n")
    end
  end)
  root:addElement(root.playerNameTimer)
end

for _, name in ipairs(ROOT_NAMES) do
  local root = LUI.roots[name]
  if root and not root.playerNamePromptInstalled then
    root.playerNamePromptInstalled = true
    startTimer(root)

    -- This builds the root again, without what others added to it
    local previousHandler = root.m_eventHandlers and root.m_eventHandlers.debug_reload
    if previousHandler then
      root:registerEventHandler("debug_reload", function(element, event)
        local result = previousHandler(element, event)
        if not asked then
          startTimer(root)
        end
        return result
      end)
    end
  end
end
