-- Shows download progress and yes/no questions in the menus. The client keeps
-- track of both, so they come back after loading a mod restarts the menus.

if Engine.GetCurrentMap() ~= "core_frontend" or type(game.polldownloads) ~= "function" then
  return
end

local ORANGE = { 1, 0.55, 0.1 }
local POLL_MS = 100
-- Long enough to be seen when a download is over in a moment
local MIN_VISIBLE_MS = 2000
local PANEL_WIDTH = 380
local PANEL_HEIGHT = 112
local PANEL_RIGHT = 64
local PANEL_BOTTOM = 96
-- Joining a server waits for this one, so it goes in the middle
local JOIN_PANEL_SCALE = 1.5
local JOIN_PANEL_BOTTOM = 130
local PADDING = 14
local BAR_WIDTH = PANEL_WIDTH - PADDING * 2
local TEXT_FONT = "fonts/RefrigeratorDeluxe-Regular.ttf"
local TITLE_FONT = "fonts/UnitedSansSmCdMd.ttf"
local MAX_TITLE_LENGTH = 36
local MAX_STATUS_LENGTH = 52
local QUESTION_OVERLAY = "ClientQuestion"

local function shorten(text, maxLength)
  text = (text or ""):gsub("%^%d", "")
  return #text > maxLength and text:sub(1, maxLength - 3) .. "..." or text
end

local function formatSize(bytes)
  local units = { "B", "KB", "MB", "GB" }
  local unit = 1
  while bytes >= 1000 and unit < #units do
    bytes = bytes / 1024
    unit = unit + 1
  end
  return string.format(unit > 2 and "%.1f %s" or "%.0f %s", bytes, units[unit])
end

local function formatTime(seconds)
  if seconds >= 3600 then
    return string.format("%dh %dm left", math.floor(seconds / 3600), math.floor(seconds % 3600 / 60))
  elseif seconds >= 60 then
    return string.format("%dm %ds left", math.floor(seconds / 60), math.floor(seconds % 60))
  end
  return string.format("%ds left", seconds)
end

local function describeProgress(state)
  if state.total <= 0 then
    return ""
  end
  local parts = { formatSize(state.done) .. " / " .. formatSize(state.total) }
  if state.speed > 1024 then
    table.insert(parts, formatSize(state.speed) .. "/s")
  end
  if state.eta >= 0 then
    table.insert(parts, formatTime(state.eta))
  end
  return table.concat(parts, "   ")
end

local function newImage(left, right, top, bottom, color, alpha)
  local image = LUI.UIImage.new()
  image:setLeftRight(true, false, left, right)
  image:setTopBottom(true, false, top, bottom)
  image:setRGB(color[1], color[2], color[3])
  image:setAlpha(alpha)
  return image
end

local function newText(top, height, font, alignment)
  local text = LUI.UIText.new()
  text:setLeftRight(true, true, PADDING, -PADDING)
  text:setTopBottom(true, false, top, top + height)
  text:setTTF(font)
  text:setAlignment(alignment)
  return text
end

local function createCancelButton()
  local button = LUI.UIElement.new()
  button:setLeftRight(false, true, -PADDING - 70, -PADDING)
  button:setTopBottom(true, false, 10, 32)
  button:setHandleMouse(true)
  button:setForceMouseEventDispatch(true)

  local label = LUI.UIText.new()
  label:setLeftRight(true, true, 0, 0)
  label:setTopBottom(true, false, 2, 20)
  label:setTTF(TEXT_FONT)
  label:setAlignment(Enum.LUIAlignment.LUI_ALIGNMENT_RIGHT)
  label:setText(Engine.Localize("MENU_CANCEL_CAPS"))
  label:setRGB(0.7, 0.7, 0.7)
  button:addElement(label)

  button:registerEventHandler("mouseenter", function()
    label:setRGB(ORANGE[1], ORANGE[2], ORANGE[3])
  end)
  button:registerEventHandler("mouseleave", function()
    label:setRGB(0.7, 0.7, 0.7)
  end)
  button:registerEventHandler("leftmousedown", function()
    game.canceldownload()
    return true
  end)
  return button
end

local function createPanel(joining)
  local panel = LUI.UIElement.new()
  if joining then
    panel:setLeftRight(false, false, -PANEL_WIDTH / 2, PANEL_WIDTH / 2)
    panel:setTopBottom(false, true, -JOIN_PANEL_BOTTOM - PANEL_HEIGHT, -JOIN_PANEL_BOTTOM)
    panel:setScale(JOIN_PANEL_SCALE)
  else
    panel:setLeftRight(false, true, -PANEL_RIGHT - PANEL_WIDTH, -PANEL_RIGHT)
    panel:setTopBottom(false, true, -PANEL_BOTTOM - PANEL_HEIGHT, -PANEL_BOTTOM)
  end
  panel.joining = joining
  panel.visibleFor = 0
  panel:setPriority(9999)
  panel:setForceMouseEventDispatch(true)

  panel:addElement(newImage(0, PANEL_WIDTH, 0, PANEL_HEIGHT, { 0.06, 0.06, 0.07 }, 0.92))
  panel:addElement(newImage(0, PANEL_WIDTH, 0, 3, ORANGE, 1))

  local left = Enum.LUIAlignment.LUI_ALIGNMENT_LEFT
  panel.title = newText(10, 24, TITLE_FONT, left)
  panel:addElement(panel.title)
  panel.status = newText(38, 18, TEXT_FONT, left)
  panel.status:setRGB(0.75, 0.75, 0.78)
  panel:addElement(panel.status)

  panel:addElement(newImage(PADDING, PADDING + BAR_WIDTH, 64, 72, { 0.2, 0.2, 0.22 }, 1))
  panel.bar = newImage(PADDING, PADDING, 64, 72, ORANGE, 1)
  panel:addElement(panel.bar)

  panel.details = newText(82, 18, TEXT_FONT, left)
  panel.details:setRGB(0.75, 0.75, 0.78)
  panel:addElement(panel.details)

  panel.cancelButton = createCancelButton()
  panel:addElement(panel.cancelButton)
  return panel
end

local function closePanel(root)
  if root.downloadPanel then
    root.downloadPanel:close()
    root.downloadPanel = nil
  end
end

local function updatePanel(root, state)
  local panel = root.downloadPanel
  if panel then
    panel.visibleFor = panel.visibleFor + POLL_MS
  end
  if not state.active then
    if panel and panel.visibleFor >= MIN_VISIBLE_MS then
      closePanel(root)
    elseif panel then
      panel.cancelButton:setAlpha(0)
    end
    return
  end
  if panel and panel.joining ~= state.joining then
    closePanel(root)
    panel = nil
  end
  if not panel then
    panel = createPanel(state.joining)
    root.downloadPanel = panel
    root:addElement(panel)
  end

  local progress = state.total > 0 and math.min(state.done / state.total, 1) or 0
  panel.title:setText(shorten(state.title, MAX_TITLE_LENGTH))
  panel.status:setText(shorten(state.status, MAX_STATUS_LENGTH))
  panel.details:setText(describeProgress(state))
  panel.bar:setLeftRight(true, false, PADDING, PADDING + BAR_WIDTH * progress)
  panel.cancelButton:setAlpha(state.cancellable and 1 or 0)
end

-- The menu in front, which is the one that can open an overlay
local function findTopMenu(root)
  local top = nil
  local child = root:getFirstChild()
  while child do
    if child.menuName and not child.occludedBy then
      top = child
    end
    child = child:getNextSibling()
  end
  return top
end

local function openQuestion(root, controller, id, title, message)
  local menu = findTopMenu(root)
  if not menu then
    return false
  end

  local function button(text, yes, selected)
    return {
      models = { displayText = text },
      properties = {
        selectIndex = selected,
        action = function(_, _, actionController, _, overlay)
          game.answerquestion(id, yes)
          GoBack(overlay, actionController)
        end,
      },
    }
  end

  CoD.OverlayUtility.AddSystemOverlay(QUESTION_OVERLAY, {
    menuName = "SystemOverlay_Compact",
    title = title,
    description = message,
    categoryType = CoD.OverlayUtility.OverlayTypes.GenericMessage,
    [CoD.OverlayUtility.GoBackPropertyName] = CoD.OverlayUtility.DefaultGoBack,
    listDatasource = function()
      DataSources.ClientQuestionList = DataSourceHelpers.ListSetup("ClientQuestionList", function()
        return { button("YES", true, true), button("NO", false, false) }
      end, true)
      return "ClientQuestionList"
    end,
  })

  local overlay = CoD.OverlayUtility.CreateOverlay(controller, menu, QUESTION_OVERLAY)
  if type(overlay) ~= "table" or type(overlay.close) ~= "function" then
    return false
  end
  -- Backing out means no. This does nothing if a button was used.
  LUI.OverrideFunction_CallOriginalSecond(overlay, "close", function()
    game.answerquestion(id, false)
  end)
  return true
end

local controller = Engine.GetPrimaryController()
-- The menus are on the first one. The others are for players in a match.
local ROOT_NAMES = { "UIRootFull", "UIRoot" .. controller }

local function hasMenu(root)
  local child = root:getFirstChild()
  while child do
    if child.menuName then
      return true
    end
    child = child:getNextSibling()
  end
  return false
end

-- The UI root with the menus the player is looking at
local function findMenuRoot()
  local first = nil
  for _, name in ipairs(ROOT_NAMES) do
    local root = LUI.roots[name]
    if root and hasMenu(root) then
      return root
    end
    first = first or root
  end
  return first
end

local handledQuestion = nil
local canAsk = true
local failed = false

local function printLine(text)
  Engine.PrintInfo(Enum.consoleLabel.LABEL_DEFAULT, text .. "\n")
end

local function update(root)
  -- When a question can't be shown here, the client shows it another way
  local state = game.polldownloads(canAsk)
  updatePanel(root, state)

  if not state.question_id then
    canAsk = true
  elseif state.question_id ~= handledQuestion then
    handledQuestion = state.question_id
    local ok, opened =
      pcall(openQuestion, root, controller, state.question_id, state.question_title, state.question_message)
    canAsk = ok and opened
    if not ok then
      printLine("Could not show a question: " .. tostring(opened))
    end
  end
end

-- On the UI root, so it stays while menus open and close
local function startTimer(root)
  if root.downloadsTimer then
    root.downloadsTimer:close()
  end
  closePanel(root)
  root.downloadsTimer = LUI.UITimer.newElementTimer(POLL_MS, false, function()
    if failed then
      return
    end
    if findMenuRoot() ~= root then
      closePanel(root)
      return
    end
    local ok, err = pcall(update, root)
    if not ok then
      -- The client shows downloads another way once this stops asking for them
      failed = true
      pcall(closePanel, root)
      printLine("Could not show downloads: " .. tostring(err))
    end
  end)
  root:addElement(root.downloadsTimer)
end

local function install(root)
  if root.downloadsInstalled then
    return
  end
  root.downloadsInstalled = true
  startTimer(root)

  -- This builds the root again, without what others added to it
  local previousHandler = root.m_eventHandlers and root.m_eventHandlers.debug_reload
  if previousHandler then
    root:registerEventHandler("debug_reload", function(element, event)
      local result = previousHandler(element, event)
      startTimer(root)
      return result
    end)
  end
end

for _, name in ipairs(ROOT_NAMES) do
  local root = LUI.roots[name]
  if root then
    install(root)
  end
end
