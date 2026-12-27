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

-- The lobby, once nothing else is in front of it
local function findLobby(root)
  local child = root:getFirstChild()
  while child do
    if child.menuName == "Lobby" and not child.occludedBy then
      return child
    end
    child = child:getNextSibling()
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

local controller = Engine.GetPrimaryController()
local root = LUI.roots["UIRoot" .. controller]
if root and not root.playerNamePromptInstalled then
  root.playerNamePromptInstalled = true
  local timer
  timer = LUI.UITimer.newElementTimer(POLL_MS, false, function()
    local lobby = findLobby(root)
    if not lobby then
      return
    end
    timer:close()
    local ok, err = pcall(openPrompt, lobby, controller)
    if not ok then
      Engine.PrintInfo(Enum.consoleLabel.LABEL_DEFAULT, "Could not ask for a name: " .. tostring(err) .. "\n")
    end
  end)
  root:addElement(timer)
end
