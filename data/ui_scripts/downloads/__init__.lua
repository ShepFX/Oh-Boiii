-- Shows download progress and yes/no questions in the menus. The client keeps
-- track of both, so they come back after loading a mod restarts the menus.

if Engine.GetCurrentMap() ~= "core_frontend" or type(game.polldownloads) ~= "function" then
  return
end

local ORANGE = { 1, 0.55, 0.1 }
local POLL_MS = 100
-- Long enough to be seen when a download is over in a moment
local MIN_VISIBLE_MS = 2000
-- As wide as the game's own "Connecting" box, and right above it when joining
local PANEL_WIDTH = 302
local PANEL_HEIGHT = 68
local JOIN_PANEL_BOTTOM = 99
local PANEL_RIGHT = 64
local PANEL_BOTTOM = 96
local PADDING = 10
local BAR_WIDTH = PANEL_WIDTH - PADDING * 2
local BAR_TOP = 35
local BAR_HEIGHT = 4
local TITLE_TOP = 8
local TITLE_HEIGHT = 22
local DETAILS_TOP = 44
local TEXT_HEIGHT = 17
local GREY = { 0.7, 0.7, 0.7 }
local WHITE = { 1, 1, 1 }
local TEXT_FONT = "fonts/RefrigeratorDeluxe-Regular.ttf"
local TITLE_FONT = "fonts/UnitedSansSmCdMd.ttf"
local MAX_TITLE_LENGTH = 30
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

-- The text on the left and on the right below the bar
local function describeProgress(state)
  if state.total > 0 and state.eta >= 0 then
    return formatSize(state.done) .. " / " .. formatSize(state.total), formatTime(state.eta)
  end
  return shorten(state.status, MAX_STATUS_LENGTH), ""
end

local function newImage(left, right, top, bottom, color, alpha)
  local image = LUI.UIImage.new()
  image:setLeftRight(true, false, left, right)
  image:setTopBottom(true, false, top, bottom)
  image:setRGB(color[1], color[2], color[3])
  image:setAlpha(alpha)
  return image
end

local function newText(top, height, font, color, alignment)
  local text = LUI.UIText.new()
  text:setLeftRight(true, true, PADDING, -PADDING)
  text:setTopBottom(true, false, top, top + height)
  text:setTTF(font)
  text:setRGB(color[1], color[2], color[3])
  text:setAlignment(alignment)
  return text
end

local function createCancelButton()
  local button = LUI.UIElement.new()
  button:setLeftRight(false, true, -PADDING - 50, 0)
  button:setTopBottom(true, false, 0, BAR_TOP)
  button:setHandleMouse(true)
  button:setForceMouseEventDispatch(true)

  local label = LUI.UIText.new()
  label:setLeftRight(true, true, 0, -PADDING)
  label:setTopBottom(true, false, TITLE_TOP + 3, TITLE_TOP + 3 + TEXT_HEIGHT)
  label:setTTF(TEXT_FONT)
  label:setAlignment(Enum.LUIAlignment.LUI_ALIGNMENT_RIGHT)
  label:setText(Engine.Localize("MENU_CANCEL_CAPS"))
  label:setRGB(GREY[1], GREY[2], GREY[3])
  button:addElement(label)

  button:registerEventHandler("mouseenter", function()
    label:setRGB(ORANGE[1], ORANGE[2], ORANGE[3])
  end)
  button:registerEventHandler("mouseleave", function()
    label:setRGB(GREY[1], GREY[2], GREY[3])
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
  else
    panel:setLeftRight(false, true, -PANEL_RIGHT - PANEL_WIDTH, -PANEL_RIGHT)
    panel:setTopBottom(false, true, -PANEL_BOTTOM - PANEL_HEIGHT, -PANEL_BOTTOM)
  end
  panel.joining = joining
  panel.visibleFor = 0
  panel:setPriority(9999)
  panel:setForceMouseEventDispatch(true)

  panel:addElement(newImage(0, PANEL_WIDTH, 0, PANEL_HEIGHT, { 0, 0, 0 }, 0.9))
  panel:addElement(newImage(0, PANEL_WIDTH, 0, 1, WHITE, 0.3))
  panel:addElement(newImage(0, PANEL_WIDTH, PANEL_HEIGHT - 1, PANEL_HEIGHT, WHITE, 0.3))
  panel:addElement(newImage(0, 1, 1, PANEL_HEIGHT - 1, WHITE, 0.3))
  panel:addElement(newImage(PANEL_WIDTH - 1, PANEL_WIDTH, 1, PANEL_HEIGHT - 1, WHITE, 0.3))

  local alignment = Enum.LUIAlignment
  panel.title = newText(TITLE_TOP, TITLE_HEIGHT, TITLE_FONT, WHITE, alignment.LUI_ALIGNMENT_LEFT)
  panel:addElement(panel.title)

  local barBottom = BAR_TOP + BAR_HEIGHT
  panel:addElement(newImage(PADDING, PADDING + BAR_WIDTH, BAR_TOP, barBottom, WHITE, 0.2))
  panel.bar = newImage(PADDING, PADDING, BAR_TOP, barBottom, ORANGE, 1)
  panel:addElement(panel.bar)

  panel.details = newText(DETAILS_TOP, TEXT_HEIGHT, TEXT_FONT, GREY, alignment.LUI_ALIGNMENT_LEFT)
  panel:addElement(panel.details)
  panel.timeLeft = newText(DETAILS_TOP, TEXT_HEIGHT, TEXT_FONT, WHITE, alignment.LUI_ALIGNMENT_RIGHT)
  panel:addElement(panel.timeLeft)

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
  local details, timeLeft = describeProgress(state)
  panel.details:setText(details)
  panel.timeLeft:setText(timeLeft)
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

local function openQuestion(root, controller, id, title, message, startsOnNo)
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
    -- The compact one has no room for more than three lines of text
    menuName = "SystemOverlay_Full",
    title = title,
    description = message,
    categoryType = CoD.OverlayUtility.OverlayTypes.GenericMessage,
    [CoD.OverlayUtility.GoBackPropertyName] = CoD.OverlayUtility.DefaultGoBack,
    listDatasource = function()
      DataSources.ClientQuestionList = DataSourceHelpers.ListSetup("ClientQuestionList", function()
        return { button("YES", true, not startsOnNo), button("NO", false, startsOnNo) }
      end, true)
      return "ClientQuestionList"
    end,
  })

  local overlay = CoD.OverlayUtility.CreateOverlay(controller, menu, QUESTION_OVERLAY) or findTopMenu(root)
  if not overlay or overlay == menu then
    return false
  end
  root.questionOverlay = overlay
  -- Backing out means no. This does nothing if a button was used.
  LUI.OverrideFunction_CallOriginalSecond(overlay, "close", function()
    root.questionOverlay = nil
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

  if root.questionOverlay and state.question_id ~= handledQuestion then
    -- It was answered or called off somewhere else
    GoBack(root.questionOverlay, controller)
    root.questionOverlay = nil
  end

  if not state.question_id then
    canAsk = true
  elseif state.question_id ~= handledQuestion then
    handledQuestion = state.question_id
    local ok, opened = pcall(
      openQuestion,
      root,
      controller,
      state.question_id,
      state.question_title,
      state.question_message,
      state.question_starts_on_no
    )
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
