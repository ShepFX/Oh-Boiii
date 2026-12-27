-- The server browser menu. The client collects, filters and sorts the servers
-- (src/client/component/server_browser.cpp), and this draws the rows in sight.

if Engine.GetCurrentMap() ~= "core_frontend" or type(game.getserverstatus) ~= "function" then
  return
end

require("ui.uieditor.widgets.horizontalScrollingTextBox_18pt")
require("ui.uieditor.widgets.Lobby.Common.FE_FocusBarContainer")
require("ui.uieditor.widgets.BackgroundFrames.GenericMenuFrame")
require("ui.uieditor.widgets.Scrollbars.verticalScrollbar")

local MENU = "LobbyServerBrowserOnline"
local POLL_MS = 150
-- A click can reach us as both a mouse and a button event
local CLICK_MS = 150

local ORANGE = { 1, 0.45, 0 }
local WHITE = { 1, 1, 1 }
local GREY = { 0.67, 0.67, 0.67 }
local DARK = { 0.12, 0.12, 0.12 }
local BLUE = { 0.45, 0.78, 1 }
local GREEN = { 0.37, 0.88, 0.37 }
local YELLOW = { 1, 0.85, 0.2 }
local AMBER = { 1, 0.54, 0.12 }
local RED = { 1, 0.25, 0.2 }

local TEXT_FONT = "fonts/RefrigeratorDeluxe-Regular.ttf"
local LABEL_FONT = "fonts/FoundryGridnik-Medium.ttf"
local NAME_FONT = "fonts/default.ttf"

local ALIGN = {
  left = Enum.LUIAlignment.LUI_ALIGNMENT_LEFT,
  center = Enum.LUIAlignment.LUI_ALIGNMENT_CENTER,
  right = Enum.LUIAlignment.LUI_ALIGNMENT_RIGHT,
}

local LIST_LEFT = 64
local LIST_WIDTH = 820
local LIST_ROWS = 19
local PANEL_LEFT = 900
local PANEL_WIDTH = 316
local PANEL_ROWS = 9
local PICTURE_TOP = 446
local PICTURE_HEIGHT = 102
-- How long a server stays picked before we get a picture for its map
local PICTURE_WAIT_MS = 300

-- In the order of the client's tabs, which count from zero
local TABS = {
  { label = "ALL", width = 64 },
  { label = "MENU_MULTIPLAYER_CAPS", width = 124 },
  { label = "MENU_ZOMBIES_CAPS", width = 96 },
  { label = "CAMPAIGN", width = 104 },
  { label = "MENU_FAVORITES_CAPS", width = 114 },
  { label = "MENU_RECENT_CAPS", width = 82 },
  { label = "MENU_FRIENDS_CAPS", width = 86 },
  { label = "MENU_LAN", width = 56 },
}
local ZOMBIES_TAB = 2
local FAVORITES_TAB = 4
local RECENT_TAB = 5
local FRIENDS_TAB = 6
local LAN_TAB = 7

-- In the order of the client's columns, which count from zero
local COLUMNS = {
  { label = "SERVER", key = "name", left = 36, right = 400, scrolling = true },
  { label = "MAP", key = "map", left = 422, right = 560, scrolling = true },
  { label = "MODE", key = "gametype", left = 568, right = 686 },
  { label = "PLAYERS", key = "players", left = 692, right = 770 },
  { label = "PING", key = "ping", left = 770, right = 810, align = "right" },
}

local FILTERS = {
  {
    key = "players",
    label = "PLAYERS",
    values = { 0, 1, 2, 3, 4 },
    names = { "Any", "Has players", "Has players and space", "Has space", "Empty" },
  },
  {
    key = "ping",
    label = "MAX PING",
    values = { 0, 50, 100, 150, 200 },
    names = { "Any", "50", "100", "150", "200" },
  },
  { key = "gametype", label = "GAME MODE", options = true },
  { key = "map", label = "MAP", options = true },
  { key = "mod", label = "MOD", options = true },
  { key = "password", label = "PASSWORD", values = { 0, 1, 2 }, names = { "Any", "Not needed", "Needed" } },
  { key = "hardcore", label = "HARDCORE", values = { 0, 1, 2 }, names = { "Any", "No", "Yes" } },
  { key = "dedicated", label = "HOST", values = { 0, 2, 1 }, names = { "Any", "Dedicated", "Player" } },
}

-- What the open menu shows. Only one can be open at a time.
local status = game.getserverstatus()
-- The filter whose options are listed in place of the filters
local openFilter = nil
local options = {}

local function shorten(text, maxLength)
  return #text > maxLength and text:sub(1, maxLength - 3) .. "..." or text
end

local function setValue(model, key, value)
  Engine.SetModelValue(Engine.CreateModel(model, key), value)
end

local function readValue(element, key)
  local model = element and element:getModel()
  local valueModel = model and Engine.GetModel(model, key)
  return valueModel and Engine.GetModelValue(valueModel)
end

-- A list that asks for its rows by number as they scroll into view
local function defineRows(name, count, fill)
  DataSources[name] = {
    prepare = function(_, list)
      local root = Engine.CreateModel(Engine.CreateModel(Engine.GetGlobalModel(), "serverBrowserMenu"), name)
      list.rowModels = {}
      for i = 1, list.vCount do
        list.rowModels[i] = Engine.CreateModel(root, "row_" .. i)
      end
    end,
    getCount = count,
    getItem = function(_, list, index)
      local model = list.rowModels[(index - 1) % #list.rowModels + 1]
      setValue(model, "index", index)
      fill(model, index)
      return model
    end,
  }
end

local function pingColor(ping)
  if ping <= 60 then
    return 1
  elseif ping <= 120 then
    return 2
  elseif ping <= 200 then
    return 3
  end
  return 4
end
local PING_COLORS = { GREEN, YELLOW, AMBER, RED, GREY }

local function describeMode(server)
  if not server.online then
    return ""
  elseif server.classicZombies then
    -- Nearly every zombies server plays this mode, so the round says more
    return server.round > 0 and "Round " .. server.round or "-"
  end
  return shorten((server.hardcore and "HC " or "") .. server.gametype, 19)
end

local function describePlayers(server)
  if not server.online then
    return ""
  end
  local text = server.players .. "/" .. server.maxPlayers
  return server.bots > 0 and text .. " +" .. server.bots .. "b" or text
end

defineRows("ServerBrowserRows", function()
  return status.shown
end, function(model, index)
  local server = game.getserverrow(index - 1)
  -- The servers changed since the last look, which the next one puts right
  if not server.address then
    server = { address = "", name = "", description = "", map = "", gametype = "", mod = "", online = false }
  end
  local isFriend = status.tab == FRIENDS_TAB

  setValue(model, "name", server.name)
  setValue(model, "map", isFriend and server.description or server.online and server.map or "Offline")
  setValue(model, "gametype", describeMode(server))
  setValue(model, "players", isFriend and "" or describePlayers(server))
  setValue(model, "ping", server.online and not isFriend and tostring(server.ping) or "")
  setValue(model, "pingColor", server.online and pingColor(server.ping) or #PING_COLORS)
  setValue(model, "empty", server.online and not isFriend and server.players == 0 and 1 or 0)
  setValue(model, "customMap", server.online and not isFriend and server.customMap and 1 or 0)
  setValue(model, "favorite", server.favorite and 1 or 0)
  setValue(model, "locked", server.password and 1 or 0)
  -- These are what joining a server goes by
  setValue(model, "connectAddr", server.address)
  setValue(model, "passwordProtected", server.password or false)

  local where = {}
  if server.online and not isFriend then
    table.insert(where, server.map)
    table.insert(where, (server.hardcore and "HC " or "") .. server.gametype)
    if server.zombies and server.round > 0 then
      table.insert(where, "Round " .. server.round)
    end
  end
  setValue(model, "where", table.concat(where, ", "))
  setValue(model, "mod", server.mod ~= "" and "Mod: " .. server.mod or "")
  setValue(model, "description", server.description)
  setValue(model, "address", isFriend and "" or server.address)
  setValue(model, "mapId", not isFriend and server.mapId or "")
  setValue(model, "pictureId", server.pictureId or "")
end)

local function filterText(filter)
  local value = status[filter.key]
  if not filter.options then
    for i, known in ipairs(filter.values) do
      if known == value then
        return filter.names[i]
      end
    end
    return tostring(value)
  end
  if value == "" then
    return "Any"
  end
  for _, option in ipairs(filter.known or {}) do
    if option.value == value then
      return option.label
    end
  end
  return value
end

local function canClearFilters()
  return status.activeFilters > 0 or status.search ~= ""
end

defineRows("ServerBrowserFilterRows", function()
  return openFilter and #options or #FILTERS + 1
end, function(model, index)
  local label, value, active
  local clears = false
  if openFilter then
    local option = options[index]
    label = shorten(option.label, 32)
    value = tostring(option.servers)
    active = option.value == status[openFilter.key]
  elseif FILTERS[index] then
    local filter = FILTERS[index]
    label = filter.label
    value = shorten(filterText(filter), 24) .. (filter.options and " >" or "")
    active = status[filter.key] ~= 0 and status[filter.key] ~= ""
  else
    label, value, active = "CLEAR FILTERS", "", false
    clears = canClearFilters()
  end
  setValue(model, "label", label)
  setValue(model, "value", value)
  setValue(model, "active", active and 1 or 0)
  setValue(model, "clears", clears and 1 or 0)
end)

local function newImage(left, right, top, bottom, color, alpha)
  local image = LUI.UIImage.new()
  image:setLeftRight(true, false, left, right)
  image:setTopBottom(true, false, top, bottom)
  image:setRGB(color[1], color[2], color[3])
  image:setAlpha(alpha or 1)
  return image
end

local function newText(left, right, top, height, font, color, align)
  local text = LUI.UIText.new()
  text:setLeftRight(true, false, left, right)
  text:setTopBottom(true, false, top, top + height)
  text:setTTF(font)
  text:setRGB(color[1], color[2], color[3])
  text:setAlignment(ALIGN[align or "left"])
  text:setAlignment(Enum.LUIAlignment.LUI_ALIGNMENT_TOP)
  return text
end

local function newScrollingText(menu, controller, left, right, top)
  local text = CoD.horizontalScrollingTextBox_18pt.new(menu, controller)
  text:setLeftRight(true, false, left, right)
  text:setTopBottom(true, false, top, top + 18)
  text.textBox:setTTF(NAME_FONT)
  text.textBox:setAlignment(ALIGN.left)
  return text
end

local function onValue(row, widget, key, apply)
  widget:linkToElementModel(row, key, true, function(model)
    local value = Engine.GetModelValue(model)
    if value ~= nil then
      apply(value)
    end
  end)
end

local function newButton(left, right, top, bottom, onHover, onClick)
  local button = LUI.UIElement.new()
  button:setLeftRight(true, false, left, right)
  button:setTopBottom(true, false, top, bottom)
  button:setHandleMouse(true)
  button:registerEventHandler("mouseenter", function()
    onHover(true)
  end)
  button:registerEventHandler("mouseleave", function()
    onHover(false)
  end)
  button:registerEventHandler("leftmouseup", function()
    onClick()
    return true
  end)
  return button
end

local function addRowWidget(row, widget)
  row:addElement(widget)
  table.insert(row.widgets, widget)
  return widget
end

-- A row's background, what addContents puts on it, and the bars around the
-- focused one. The bars go last, because the game doesn't draw what comes after
-- them in a row while they are hidden.
local function newRow(class, menu, controller, width, height, addContents)
  local row = LUI.UIElement.new()
  row:setUseStencil(false)
  row:setClass(class)
  row.soundSet = "default"
  row:setLeftRight(true, false, 0, width)
  row:setTopBottom(true, false, 0, height)
  row:makeFocusable()
  row:setHandleMouse(true)
  row.anyChildUsesUpdateState = true

  local background = newImage(0, width, 0, height, { 0.2, 0.2, 0.2 }, 0.8)
  row:addElement(background)

  row.widgets = {}
  addContents(row)

  local bars = {}
  for _, top in ipairs({ -2, height - 2 }) do
    local bar = CoD.FE_FocusBarContainer.new(menu, controller)
    bar:setLeftRight(true, false, -2, width + 2)
    bar:setTopBottom(true, false, top, top + 4)
    bar:setAlpha(0)
    table.insert(bars, addRowWidget(row, bar))
  end

  local function look(shade, barAlpha)
    return function()
      row:setupElementClipCounter(1 + #bars)
      background:completeAnimation()
      background:setRGB(shade, shade, shade)
      row.clipFinished(background, {})
      for _, bar in ipairs(bars) do
        bar:completeAnimation()
        bar:setAlpha(barAlpha)
        row.clipFinished(bar, {})
      end
    end
  end
  row.clipsPerState = {
    DefaultState = { DefaultClip = look(0.2, 0), Focus = look(0.28, 1), Over = look(0.36, 0) },
  }

  LUI.OverrideFunction_CallOriginalSecond(row, "close", function(element)
    for _, widget in ipairs(element.widgets) do
      widget:close()
    end
  end)
  return row
end

-- Three blocks with a fourth added on, in front of maps that aren't the game's
local function newCustomMapBlocks(left, top, scale)
  local blocks = {}
  for i, at in ipairs({ { 0, 1.5 }, { 0, 7 }, { 5.5, 7 }, { 7, 0 } }) do
    local x, y = left + at[1] * scale, top + at[2] * scale
    blocks[i] = newImage(x, x + 5 * scale, y, y + 5 * scale, BLUE, 0)
  end
  return blocks
end

local function addCustomMapIcon(row, left, top)
  for _, block in ipairs(newCustomMapBlocks(left, top, 1)) do
    addRowWidget(row, block)
    onValue(row, block, "customMap", function(custom)
      block:setAlpha(custom)
    end)
  end
end

local function addServerColumns(row, menu, controller)
  local favorite = addRowWidget(row, newImage(2, 18, 3, 19, WHITE, 0))
  favorite:setImage(RegisterImage("uie_t7_arena_star_petit_yellow"))
  onValue(row, favorite, "favorite", function(value)
    favorite:setAlpha(value)
  end)

  local lock = addRowWidget(row, newImage(18, 34, 3, 19, WHITE, 0))
  lock:setImage(RegisterImage("uie_t7_icon_serverbrowser_protected"))
  onValue(row, lock, "locked", function(value)
    lock:setAlpha(value)
  end)

  for i, column in ipairs(COLUMNS) do
    local text
    if column.scrolling then
      text = newScrollingText(menu, controller, column.left, column.right, 2)
    else
      text = newText(column.left, column.right, 2, 18, TEXT_FONT, i == 3 and GREY or WHITE, column.align)
    end
    addRowWidget(row, text)
    onValue(row, text, column.key, function(value)
      (text.textBox or text):setText(value)
    end)
    if column.key ~= "ping" then
      -- So the servers with someone on them stand out
      onValue(row, text, "empty", function(empty)
        text:setAlpha(empty == 1 and 0.5 or 1)
      end)
    end
    if column.key == "ping" then
      onValue(row, text, "pingColor", function(value)
        local color = PING_COLORS[value]
        text:setRGB(color[1], color[2], color[3])
      end)
    elseif column.key == "map" then
      addCustomMapIcon(row, column.left - 16, 5)
      onValue(row, text, "customMap", function(custom)
        local color = custom == 1 and BLUE or WHITE
        text.textBox:setRGB(color[1], color[2], color[3])
      end)
    end
  end
end

CoD.ServerBrowserMenuRow = InheritFrom(LUI.UIElement)
CoD.ServerBrowserMenuRow.new = function(menu, controller)
  local row = newRow(CoD.ServerBrowserMenuRow, menu, controller, LIST_WIDTH, 22, function(row)
    addServerColumns(row, menu, controller)
  end)
  row.id = "ServerBrowserMenuRow"

  -- The first click picks a server, the second joins it
  row:registerEventHandler("leftmousedown", function()
    if row:isInFocus() then
      menu.joinServer(row)
    end
  end)
  return row
end

local function addFilterTexts(row)
  local label = addRowWidget(row, newText(10, 220, 5, 18, TEXT_FONT, GREY))
  local value = addRowWidget(row, newText(110, PANEL_WIDTH - 10, 5, 18, TEXT_FONT, WHITE, "right"))
  onValue(row, label, "label", function(text)
    label:setText(text)
  end)
  onValue(row, label, "clears", function(clears)
    local color = clears == 1 and ORANGE or GREY
    label:setRGB(color[1], color[2], color[3])
  end)
  onValue(row, value, "value", function(text)
    value:setText(text)
  end)
  onValue(row, value, "active", function(active)
    local color = active == 1 and ORANGE or WHITE
    value:setRGB(color[1], color[2], color[3])
  end)
end

CoD.ServerBrowserMenuFilter = InheritFrom(LUI.UIElement)
CoD.ServerBrowserMenuFilter.new = function(menu, controller)
  local row = newRow(CoD.ServerBrowserMenuFilter, menu, controller, PANEL_WIDTH, 28, addFilterTexts)
  row.id = "ServerBrowserMenuFilter"

  row:registerEventHandler("leftmouseup", function()
    menu.useFilter(row)
    return true
  end)
  return row
end

local function newList(menu, controller, source, widget, left, width, top, rows, height)
  local list = LUI.UIList.new(menu, controller, 2, 0, nil, false, false, 0, 0, false, false)
  list:makeFocusable()
  list:setLeftRight(true, false, left, left + width)
  list:setTopBottom(true, false, top, top + rows * (height + 2))
  list:setWidgetType(widget)
  list:setVerticalCount(rows)
  list:setSpacing(2)
  list:setVerticalScrollbar(CoD.verticalScrollbar)
  list:setDataSource(source)
  return list
end

-- The client doesn't know what players call the maps and game modes
local function nameServers()
  local unnamed = game.getunnamedservers()
  for _, map in ipairs(unnamed.maps) do
    game.nameservermap(map, Engine.Localize(MapNameToLocalizedMapName(map) or map))
  end
  for _, gametype in ipairs(unnamed.gametypes) do
    game.nameservergametype(gametype, Engine.Localize(GetGameTypeDisplayString(gametype) or gametype))
  end
end

local function emptyMessage()
  if status.refreshing then
    return "Looking for servers..."
  elseif status.total > 0 then
    return "No servers match your search and filters."
  elseif status.failed then
    return "Couldn't reach the server list. Press refresh to try again."
  elseif status.tab == FAVORITES_TAB then
    return "You have no favorites yet. Pick a server and press Add Favorite to list it here."
  elseif status.tab == RECENT_TAB then
    return "Servers you join are listed here."
  elseif status.tab == FRIENDS_TAB then
    return "You haven't added any friends yet."
  elseif status.tab == LAN_TAB then
    return "No servers found on your network."
  end
  return "No servers found."
end

local function addTabs(menu)
  local tabs = {}
  local left = LIST_LEFT
  for i, definition in ipairs(TABS) do
    local tab = { index = i - 1 }
    local button = newButton(left, left + definition.width, 88, 118, function(hovered)
      tab.hovered = hovered
      menu.paintTabs()
    end, function()
      menu.openTab(tab.index)
    end)
    tab.background = newImage(0, definition.width, 0, 30, DARK, 0.9)
    tab.label = newText(0, definition.width, 7, 16, LABEL_FONT, WHITE, "center")
    tab.label:setText(Engine.Localize(definition.label))
    button:addElement(tab.background)
    button:addElement(tab.label)
    menu:addElement(button)
    table.insert(tabs, tab)
    left = left + definition.width + 4
  end

  menu.paintTabs = function()
    for _, tab in ipairs(tabs) do
      local current = tab.index == status.tab
      local background = current and ORANGE or tab.hovered and { 0.26, 0.26, 0.26 } or DARK
      local label = current and { 0, 0, 0 } or tab.hovered and WHITE or GREY
      tab.background:setRGB(background[1], background[2], background[3])
      tab.label:setRGB(label[1], label[2], label[3])
    end
  end
end

local function addSearch(menu, controller)
  local background = newImage(0, 660, 0, 30, { 0.08, 0.08, 0.08 }, 0.95)
  local field = newButton(LIST_LEFT, LIST_LEFT + 660, 126, 156, function(hovered)
    local shade = hovered and 0.16 or 0.08
    background:setRGB(shade, shade, shade)
  end, function()
    menu.openSearch()
  end)
  local text = newText(12, 648, 6, 18, NAME_FONT, GREY)
  field:addElement(background)
  field:addElement(text)
  menu:addElement(field)
  menu.searchText = text

  menu.openSearch = function()
    Engine.SetDvar("ui_keyboard_dvar_edit", status.search)
    ShowKeyboard(menu, menu, controller, "KEYBOARD_TYPE_SERVER_FILTER_KEYWORDS")
  end
  menu:registerEventHandler("ui_keyboard_input", function(_, event)
    if event.type ~= Enum.KeyboardType.KEYBOARD_TYPE_SERVER_FILTER_KEYWORDS then
      return false
    end
    local search = (event.input or ""):match("^%s*(.-)%s*$")
    game.setserversearch(search)
    menu.update(true)
    return true
  end)
end

local function addColumns(menu)
  menu:addElement(newImage(LIST_LEFT, LIST_LEFT + LIST_WIDTH, 162, 184, DARK, 0.9))
  local labels = {}
  for i, column in ipairs(COLUMNS) do
    local width = column.right - column.left
    local label = newText(0, width, 3, 16, LABEL_FONT, GREY, column.align)
    -- Before the label, or after one on the right, so the label stays put
    local arrowLeft = column.align == "right" and column.right + 1 or column.left - 12
    local arrow = newImage(LIST_LEFT + arrowLeft, LIST_LEFT + arrowLeft + 9, 171, 175.5, ORANGE, 0)
    arrow:setImage(RegisterImage("uie_img_t7_menu_arrow"))
    local hovered = false
    local function paint()
      local sorted = status.sort == i - 1
      local color = sorted and ORANGE or hovered and WHITE or GREY
      label:setRGB(color[1], color[2], color[3])
      label:setText(column.key == "gametype" and status.tab == ZOMBIES_TAB and "ROUND" or column.label)
      arrow:setAlpha(sorted and 1 or 0)
      -- The image points down
      arrow:setZRot(status.descending and 0 or 180)
    end
    local button = newButton(LIST_LEFT + column.left, LIST_LEFT + column.right, 162, 184, function(value)
      hovered = value
      paint()
    end, function()
      game.sortservers(i - 1)
      menu.update()
    end)
    button:addElement(label)
    menu:addElement(button)
    menu:addElement(arrow)
    table.insert(labels, paint)
  end
  menu.paintColumns = function()
    for _, paint in ipairs(labels) do
      paint()
    end
  end
end

-- The picked server's map: the game's own picture, or the Workshop's for a
-- custom map. Without one, a custom map gets its icon.
local function addPicture(menu)
  -- Cuts off what doesn't fit
  local frame = LUI.UIElement.new()
  frame:setLeftRight(true, false, PANEL_LEFT, PANEL_LEFT + PANEL_WIDTH)
  frame:setTopBottom(true, false, PICTURE_TOP, PICTURE_TOP + PICTURE_HEIGHT)
  frame:setUseStencil(true)
  frame:addElement(newImage(0, PANEL_WIDTH, 0, PICTURE_HEIGHT, DARK))
  local blocks = newCustomMapBlocks((PANEL_WIDTH - 48) / 2, (PICTURE_HEIGHT - 48) / 2, 4)
  for _, block in ipairs(blocks) do
    frame:addElement(block)
  end
  local picture = newImage(0, PANEL_WIDTH, 0, PICTURE_HEIGHT, WHITE, 0)
  frame:addElement(picture)
  menu:addElement(frame)

  local function show(image, aspect)
    -- Wide pictures fill the frame, and squarer ones are shown whole
    local width = PICTURE_HEIGHT * aspect
    if aspect >= 1.5 then
      width = math.max(width, PANEL_WIDTH)
    end
    local height = width / aspect
    local left, top = (PANEL_WIDTH - width) / 2, (PICTURE_HEIGHT - height) / 2
    picture:setLeftRight(true, false, left, left + width)
    picture:setTopBottom(true, false, top, top + height)
    picture:setImage(RegisterImage(image))
    picture:setAlpha(1)
  end

  local shownMap = nil
  -- The custom map whose picture hasn't come in yet
  local waitingFor = nil
  local pickedAt = 0

  menu.updatePicture = function()
    local map = status.shown > 0 and readValue(menu.selected, "mapId") or ""
    local id = map ~= "" and readValue(menu.selected, "pictureId") or ""
    local custom = map ~= "" and readValue(menu.selected, "customMap") == 1
    if shownMap ~= map .. "/" .. id then
      shownMap = map .. "/" .. id
      picture:setAlpha(0)
      for _, block in ipairs(blocks) do
        block:setAlpha(custom and 1 or 0)
      end
      waitingFor = custom and id ~= "" and id or nil
      pickedAt = Engine.milliseconds()
      local image = map ~= "" and not custom and CoD.GetMapValue(map, "previewImage", "$black") or "$black"
      if image ~= "$black" then
        show(image, 16 / 9)
      end
    end
    if waitingFor and Engine.milliseconds() - pickedAt >= PICTURE_WAIT_MS then
      local image, aspect = ModsMenu.GetPreview(waitingFor)
      if image then
        waitingFor = nil
        show(image, aspect)
      end
    end
  end
end

local function addDetails(menu, controller)
  menu:addElement(newImage(PANEL_LEFT, PANEL_LEFT + PANEL_WIDTH, 444, 640, { 0.07, 0.07, 0.07 }, 0.95))
  menu:addElement(newImage(PANEL_LEFT, PANEL_LEFT + PANEL_WIDTH, 444, 446, ORANGE))
  local lines = {}
  for i, key in ipairs({ "name", "where", "mod", "description", "address" }) do
    local text = newScrollingText(menu, controller, PANEL_LEFT + 12, PANEL_LEFT + PANEL_WIDTH - 12, 550)
    local color = i == 1 and WHITE or GREY
    text.textBox:setRGB(color[1], color[2], color[3])
    menu:addElement(text)
    lines[i] = { key = key, text = text }
  end
  addPicture(menu)

  menu.showDetails = function()
    local shown = {}
    for _, line in ipairs(lines) do
      local value = status.shown > 0 and readValue(menu.selected, line.key) or ""
      line.text.textBox:setText(value)
      if value ~= "" then
        table.insert(shown, line.text)
      end
    end
    -- Without gaps, and closer together when there are many
    local height = #shown > 4 and 18 or 21
    for i, text in ipairs(shown) do
      local top = 550 + (i - 1) * height
      text:setTopBottom(true, false, top, top + 18)
    end
    menu.updatePicture()
  end
  LUI.OverrideFunction_CallOriginalSecond(menu, "close", function()
    for _, line in ipairs(lines) do
      line.text:close()
    end
  end)
end

local function addFilters(menu, controller)
  menu.filterTitle = newText(PANEL_LEFT, PANEL_LEFT + 200, 132, 20, LABEL_FONT, WHITE)
  menu.filterCount = newText(PANEL_LEFT + 200, PANEL_LEFT + PANEL_WIDTH, 134, 16, LABEL_FONT, ORANGE, "right")
  menu:addElement(menu.filterTitle)
  menu:addElement(menu.filterCount)
  local list = newList(
    menu,
    controller,
    "ServerBrowserFilterRows",
    CoD.ServerBrowserMenuFilter,
    PANEL_LEFT,
    PANEL_WIDTH,
    162,
    PANEL_ROWS,
    28
  )
  list.id = "Filters"
  menu:addElement(list)
  menu.Filters = list

  menu.closeOptions = function()
    openFilter = nil
    menu.update(true)
  end

  menu.clearFilters = function()
    game.resetserverfilters()
    game.setserversearch("")
    menu.closeOptions()
  end

  local lastUse = 0
  menu.useFilter = function(element)
    local now = Engine.milliseconds()
    local index = readValue(element, "index")
    if not index or now - lastUse < CLICK_MS then
      return
    end
    lastUse = now

    if openFilter then
      if options[index] then
        game.setserveroption(openFilter.key, options[index].value)
      end
      menu.closeOptions()
      return
    end

    local filter = FILTERS[index]
    if not filter then
      menu.clearFilters()
      return
    elseif filter.options then
      options = game.getserveroptions(filter.key)
      filter.known = options
      openFilter = filter
    else
      local nextValue = filter.values[1]
      for i, value in ipairs(filter.values) do
        if value == status[filter.key] then
          nextValue = filter.values[i % #filter.values + 1]
        end
      end
      game.setserverfilter(filter.key, nextValue)
    end
    menu.update(true)
  end
end

local function addServers(menu, controller)
  local list =
    newList(menu, controller, "ServerBrowserRows", CoD.ServerBrowserMenuRow, LIST_LEFT, LIST_WIDTH, 186, LIST_ROWS, 22)
  list.id = "Servers"
  menu:addElement(list)
  menu.Servers = list

  menu.countText = newText(LIST_LEFT + 670, LIST_LEFT + LIST_WIDTH, 132, 18, TEXT_FONT, GREY, "right")
  menu:addElement(menu.countText)
  menu.emptyText = newText(LIST_LEFT, LIST_LEFT + LIST_WIDTH, 380, 20, NAME_FONT, GREY, "center")
  menu:addElement(menu.emptyText)

  list:registerEventHandler("list_item_gain_focus", function(element)
    menu.selected = element
    -- Once someone is past the first server, rows mustn't move away from them
    game.holdserverorder((readValue(element, "index") or 1) > 1)
    menu.showDetails()
    menu.updateFavoritePrompt()
    return true
  end)

  menu.joinServer = function(element)
    local address = readValue(element, "connectAddr")
    if address and address ~= "" then
      JoinServerBrowser(menu, element, controller, menu)
    end
  end
end

-- The prompts at the bottom follow the list that has focus
local function updatePromptsOnFocus(menu, controller, list)
  list:registerEventHandler("gain_focus", function(element, event)
    local result
    if element.gainFocus then
      result = element:gainFocus(event)
    elseif element.super.gainFocus then
      result = element.super:gainFocus(event)
    end
    menu.focusedList = element
    CoD.Menu.UpdateButtonShownState(element, menu, controller, Enum.LUIButton.LUI_KEY_XBA_PSCROSS)
    CoD.Menu.UpdateButtonShownState(element, menu, controller, Enum.LUIButton.LUI_KEY_XBY_PSTRIANGLE)
    return result
  end)
end

-- What the favorite button does to the picked server
local function favoriteLabel(menu)
  local address = readValue(menu.selected, "connectAddr")
  -- Friends are listed by who they are, not by a server's address
  if status.shown == 0 or status.tab == FRIENDS_TAB or not address or address == "" then
    return ""
  end
  return readValue(menu.selected, "favorite") == 1 and "Remove Favorite" or "Add Favorite"
end

local function addButtons(menu, controller)
  -- A label can be a function, for one that changes
  local function add(element, button, key, label, action)
    menu:AddButtonCallbackFunction(element, controller, Enum.LUIButton[button], key, function(focused)
      action(focused)
      return true
    end, function(_, currentMenu)
      local text = type(label) == "function" and label() or label
      CoD.Menu.SetButtonLabel(currentMenu, Enum.LUIButton[button], text)
      return text ~= ""
    end, false)
  end

  add(menu.Servers, "LUI_KEY_XBA_PSCROSS", "ENTER", "MENU_JOIN_GAME", menu.joinServer)
  add(menu.Filters, "LUI_KEY_XBA_PSCROSS", "ENTER", "MENU_SELECT", menu.useFilter)
  add(menu, "LUI_KEY_XBB_PSCIRCLE", nil, "MENU_BACK", function()
    if openFilter then
      menu.closeOptions()
    else
      GoBack(menu, controller)
    end
  end)
  add(menu, "LUI_KEY_XBX_PSSQUARE", "R", "MENU_REFRESH", function()
    game.refreshservers(true)
    menu.update()
  end)
  add(menu.Servers, "LUI_KEY_XBY_PSTRIANGLE", "F", function()
    return favoriteLabel(menu)
  end, function(element)
    local address = readValue(element, "connectAddr")
    if address and address ~= "" then
      game.togglefavoriteserver(address)
      menu.update()
    end
  end)
  -- Takes the favorite prompt away again while the filters have focus
  add(menu.Filters, "LUI_KEY_XBY_PSTRIANGLE", "F", "", function() end)
  add(menu, "LUI_KEY_START", "S", "Search", menu.openSearch)
  add(menu, "LUI_KEY_BACK", "C", function()
    return canClearFilters() and "Clear Filters" or ""
  end, function()
    if canClearFilters() then
      menu.clearFilters()
    end
  end)
  add(menu, "LUI_KEY_LB", nil, "", function()
    menu.openTab((status.tab - 1) % #TABS)
  end)
  add(menu, "LUI_KEY_RB", nil, "", function()
    menu.openTab((status.tab + 1) % #TABS)
  end)

  menu.updateFavoritePrompt = function()
    if menu.focusedList == menu.Servers then
      CoD.Menu.UpdateButtonShownState(menu.Servers, menu, controller, Enum.LUIButton.LUI_KEY_XBY_PSTRIANGLE)
    end
  end
  updatePromptsOnFocus(menu, controller, menu.Servers)
  updatePromptsOnFocus(menu, controller, menu.Filters)
end

local function addUpdates(menu, controller)
  local shownRevision = nil

  -- Draws what changed since the last time
  menu.update = function(filtersChanged)
    nameServers()
    status = game.getserverstatus()

    if status.revision ~= shownRevision then
      shownRevision = status.revision
      menu.Servers:updateDataSource(false, false)
      menu.showDetails()
      menu.updateFavoritePrompt()
      CoD.Menu.UpdateButtonShownState(menu, menu, controller, Enum.LUIButton.LUI_KEY_BACK)
    end
    if filtersChanged then
      menu.Filters:updateDataSource(false, false)
    end

    menu.updatePicture()
    menu.paintTabs()
    menu.paintColumns()
    menu.searchText:setText(status.search ~= "" and status.search or "Search by name, map, mode or mod")
    menu.countText:setText(status.shown .. " of " .. status.total .. (status.refreshing and " ..." or ""))
    menu.emptyText:setText(status.shown == 0 and emptyMessage() or "")
    menu.filterTitle:setText(openFilter and openFilter.label or "FILTERS")
    menu.filterCount:setText(not openFilter and status.activeFilters > 0 and status.activeFilters .. " ACTIVE" or "")
  end

  menu.openTab = function(index)
    openFilter = nil
    game.setservertab(index)
    menu.update(true)
  end

  menu:addElement(LUI.UITimer.newElementTimer(POLL_MS, false, function()
    menu.update()
  end))
end

-- Under the original menu's name, so everything that opens it opens this one
LUI.createMenu[MENU] = function(controller)
  local menu = CoD.Menu.NewForUIEditor(MENU)
  menu.soundSet = "default"
  menu:setOwner(controller)
  menu:setLeftRight(true, true, 0, 0)
  menu:setTopBottom(true, true, 0, 0)
  menu:playSound("menu_open", controller)
  menu.buttonModel = Engine.CreateModel(Engine.GetModelForController(controller), MENU .. ".buttonPrompts")
  menu.anyChildUsesUpdateState = true

  openFilter = nil
  game.refreshservers(false)
  status = game.getserverstatus()

  local background = LUI.UIImage.new()
  background:setLeftRight(true, true, 0, 0)
  background:setTopBottom(true, true, 0, 0)
  background:setRGB(0.04, 0.04, 0.05)
  background:setAlpha(1)
  menu:addElement(background)

  local frame = CoD.GenericMenuFrame.new(menu, controller)
  frame:setLeftRight(true, true, 0, 0)
  frame:setTopBottom(true, true, 0, 0)
  local title = Engine.Localize("MENU_SERVER_BROWSER_CAPS")
  frame.titleLabel:setText(title)
  frame.cac3dTitleIntermediary0.FE3dTitleContainer0.MenuTitle.TextBox1.Label0:setText(title)
  menu:addElement(frame)

  addTabs(menu)
  addSearch(menu, controller)
  addColumns(menu)
  addServers(menu, controller)
  addFilters(menu, controller)
  addDetails(menu, controller)
  addUpdates(menu, controller)
  addButtons(menu, controller)

  menu.Servers.navigation = { right = menu.Filters }
  menu.Filters.navigation = { left = menu.Servers }
  if CoD.Menu.AddNavigationHandler then
    CoD.Menu.AddNavigationHandler(menu, menu, controller)
  end

  frame:setModel(menu.buttonModel, controller)
  menu.update(true)
  menu:processEvent({ name = "menu_loaded", controller = controller })
  menu:processEvent({ name = "update_state", menu = menu })
  if not menu:restoreState() then
    menu.Servers:processEvent({ name = "gain_focus", controller = controller })
  end

  LUI.OverrideFunction_CallOriginalSecond(menu, "close", function(element)
    game.holdserverorder(false)
    frame:close()
    element.Servers:close()
    element.Filters:close()
    Engine.UnsubscribeAndFreeModel(Engine.GetModel(Engine.GetModelForController(controller), MENU .. ".buttonPrompts"))
  end)
  return menu
end
