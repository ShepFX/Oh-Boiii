if Engine.IsUsingMods() and Engine.UsingModsUgcName() ~= "" and Engine.UsingModsUgcName() ~= "usermaps" then
  return
end

DataSources.OptionPCGraphicsCard = DataSourceHelpers.ListSetup("PC.OptionPCGraphicsCard", function()
  return {
    { models = { value = 0, valueDisplay = "Windows Default" } },
    { models = { value = 1, valueDisplay = "Power Saving" } },
    { models = { value = 2, valueDisplay = "High Performance" } },
  }
end, true)

-- The render resolution, in percent, that goes with each FSR mode. The client
-- has the same list in fsr.cpp.
local FSR_RENDER_RESOLUTION = { [0] = 100, 77, 67, 59, 50 }

DataSources.OptionPCGraphicsFsr = DataSourceHelpers.ListSetup("PC.OptionPCGraphicsFsr", function()
  return {
    { models = { value = 0, valueDisplay = "MENU_DISABLED" } },
    { models = { value = 1, valueDisplay = "Ultra Quality (77%)" } },
    { models = { value = 2, valueDisplay = "Quality (67%)" } },
    { models = { value = 3, valueDisplay = "Balanced (59%)" } },
    { models = { value = 4, valueDisplay = "Performance (50%)" } },
  }
end, true)

DataSources.OptionPCGraphicsFsrSharpness = DataSourceHelpers.ListSetup("PC.OptionPCGraphicsFsrSharpness", function()
  return {
    { models = { value = 0, valueDisplay = "Low" } },
    { models = { value = 1, valueDisplay = "Medium" } },
    { models = { value = 2, valueDisplay = "High" } },
  }
end, true)

-- The game goes to windowed mode when a full screen window loses focus, and then
-- reads every setting again. Picks that haven't been applied yet are kept here, so
-- FSR and the render resolution that goes with it can't be split up by that.
local pendingGpuPreference = nil
local pendingRenderResolution = nil
local pendingDvars = {}

local function clearPending()
  pendingGpuPreference = nil
  pendingRenderResolution = nil
  pendingDvars = {}
end

local function getRenderResolution()
  return pendingRenderResolution or tonumber(Engine.GetHardwareProfileValueAsString("r_sceneResolutionMultiplier"))
end

local function setRenderResolution(percent)
  pendingRenderResolution = percent
  Engine.SetHardwareProfileValue("r_sceneResolutionMultiplier", percent)
end

-- The game's own list goes up in steps of 10, so the resolution FSR picked has
-- to be added or the option would show nothing
DataSources.OptionPCGraphicsRenderResolution = DataSourceHelpers.ListSetup(
  "PC.OptionPCGraphicsRenderResolution",
  function()
    local width, height = string.match(Engine.GetHardwareProfileValueAsString("r_mode"), "(%d+)x(%d+)")
    local current = getRenderResolution()
    local percentages = {}
    local listed = false
    for percent = 50, Engine.GetMaxSceneResolutionMultiplier(width, height), 10 do
      listed = listed or percent == current
      table.insert(percentages, percent)
    end
    if current and not listed then
      table.insert(percentages, current)
      table.sort(percentages)
    end

    local options = {}
    for _, percent in ipairs(percentages) do
      table.insert(options, {
        models = {
          value = percent,
          valueDisplay = string.format("%d%% - %dx%d", percent, percent * width / 100, percent * height / 100),
        },
      })
    end
    return options
  end,
  true
)

local function getDvarOption(dvar)
  return pendingDvars[dvar] or Engine.DvarInt(nil, dvar)
end

-- FSR only runs at its own render resolution, so it counts as off when that was
-- changed elsewhere, for example by resetting the settings
local function getFsrMode()
  local mode = getDvarOption("boiii_fsr")
  if mode ~= 0 and getRenderResolution() ~= FSR_RENDER_RESOLUTION[mode] then
    return 0
  end
  return mode
end

local applyGraphicsOptions = ApplyPCGraphicsOptions
ApplyPCGraphicsOptions = function(...)
  if pendingRenderResolution ~= nil then
    Engine.SetHardwareProfileValue("r_sceneResolutionMultiplier", pendingRenderResolution)
  end
  applyGraphicsOptions(...)
  if pendingGpuPreference ~= nil then
    game.setgpupreference(pendingGpuPreference)
  end
  for dvar, value in pairs(pendingDvars) do
    Engine.SetDvar(dvar, value)
  end
  clearPending()
end

local revertGraphicsOptions = CoD.PCUtil.RevertUnsavedGraphicsOptions
CoD.PCUtil.RevertUnsavedGraphicsOptions = function(...)
  clearPending()
  return revertGraphicsOptions(...)
end

-- The game calls this when the menu opens and once the changes were applied,
-- reverted or reset, so a pick can't be left over from a menu that was closed
local freeOptionsDirtyModel = CoD.PCUtil.FreeOptionsDirtyModel
CoD.PCUtil.FreeOptionsDirtyModel = function(...)
  clearPending()
  return freeOptionsDirtyModel(...)
end

DataSources.OptionGraphicsVideo = DataSourceHelpers.ListSetup("PC.OptionGraphicsVideo", function(controller)
  -- boiii_fsr set without its render resolution does nothing, and would switch FSR
  -- on by surprise once that resolution is picked
  if pendingDvars["boiii_fsr"] == nil and Engine.DvarInt(nil, "boiii_fsr") ~= 0 and getFsrMode() == 0 then
    Engine.SetDvar("boiii_fsr", 0)
  end

  -- The game's menu shows 14 rows and gives a script error when a dropdown opens
  -- in a longer list, so there's no room left here
  local videoSettings = {}
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_DISPLAY_MODE",
      description = "PLATFORM_DISPLAY_MODE_DESC",
      profileVarName = "r_fullscreen",
      datasource = "OptionPCGraphicsDisplayMode",
      widgetType = "dropdown",
    },
    properties = CoD.PCUtil.DependantDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_MONITOR",
      description = "PLATFORM_MONITOR_DESC",
      profileVarName = "r_monitor",
      datasource = "OptionPCGraphicsMonitor",
      widgetType = "dropdown",
      disabledFunction = function()
        return Engine.GetHardwareProfileValueAsString("r_fullscreen") == "0"
      end,
    },
    properties = CoD.PCUtil.DependantDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "Graphics Card",
      description = "Which graphics card runs the game. Pick High Performance if the game lags on a laptop. Needs a game restart to apply.",
      profileVarName = "gpu_preference",
      profileType = "function",
      getFunction = function()
        return pendingGpuPreference or game.getgpupreference()
      end,
      setFunction = function(_, value)
        pendingGpuPreference = value
      end,
      datasource = "OptionPCGraphicsCard",
      widgetType = "dropdown",
    },
    properties = CoD.PCUtil.OptionsGenericDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_SCREEN_RESOLUTION",
      description = "PLATFORM_SCREEN_RESOLUTION_DESC",
      profileVarName = "r_mode",
      datasource = "OptionPCGraphicsScreenResolution",
      widgetType = "dropdown",
      disabledFunction = function()
        return Engine.GetHardwareProfileValueAsString("r_fullscreen") == "2"
      end,
    },
    properties = CoD.PCUtil.DependantDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_REFRESH_RATE",
      description = "PLATFORM_REFRESH_RATE_DESC",
      profileVarName = "r_refreshRate",
      datasource = "OptionPCGraphicsRefreshRate",
      widgetType = "dropdown",
      disabledFunction = function()
        return Engine.GetHardwareProfileValueAsString("r_fullscreen") ~= "1"
      end,
    },
    properties = CoD.PCUtil.OptionsGenericDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_SCENE_RESOLUTION_RATIO",
      description = "PLATFORM_SCENE_RESOLUTION_RATIO_DESC",
      profileVarName = "r_sceneResolutionMultiplier",
      profileType = "function",
      getFunction = getRenderResolution,
      setFunction = function(_, value)
        setRenderResolution(value)
      end,
      datasource = "OptionPCGraphicsRenderResolution",
      widgetType = "dropdown",
      disabledFunction = function()
        return getFsrMode() ~= 0
      end,
    },
    properties = CoD.PCUtil.DependantDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "FSR Upscaling",
      description = "Draws the 3D picture smaller for more FPS, then sharpens it back up to your screen with AMD FSR 1. Menus and the HUD stay at full resolution. Works on any graphics card and sets Render Resolution for you.",
      profileVarName = "boiii_fsr",
      profileType = "function",
      getFunction = getFsrMode,
      setFunction = function(_, value)
        pendingDvars["boiii_fsr"] = value
        setRenderResolution(FSR_RENDER_RESOLUTION[value])
      end,
      datasource = "OptionPCGraphicsFsr",
      widgetType = "dropdown",
    },
    properties = CoD.PCUtil.DependantDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "FSR Sharpness",
      description = "How much FSR sharpens the picture. Lower it if edges shimmer or look harsh.",
      profileVarName = "boiii_fsrSharpness",
      profileType = "function",
      getFunction = function()
        return getDvarOption("boiii_fsrSharpness")
      end,
      setFunction = function(_, value)
        pendingDvars["boiii_fsrSharpness"] = value
      end,
      datasource = "OptionPCGraphicsFsrSharpness",
      widgetType = "dropdown",
      disabledFunction = function()
        return getFsrMode() == 0
      end,
    },
    properties = CoD.PCUtil.OptionsGenericDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_DISPLAY_GAMMA",
      description = "PLATFORM_DISPLAY_GAMMA_DESC",
      profileVarName = "r_videoMode",
      datasource = "OptionPCGraphicsDisplayGamma",
      widgetType = "dropdown",
    },
    properties = CoD.PCUtil.OptionsGenericDropdownProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_BRIGHTNESS",
      description = "PLATFORM_BRIGHTNESS_DESC",
      profileVarName = "r_sceneBrightness",
      profileType = "user",
      lowValue = -1,
      highValue = 1,
      widgetType = "slider",
    },
    properties = CoD.PCUtil.OptionsGenericSliderProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_FOV",
      description = "PLATFORM_FOV_DESC",
      profileVarName = "cg_fov_default",
      lowValue = 65,
      highValue = 120,
      useIntegerDisplay = 1,
      widgetType = "slider",
    },
    properties = CoD.PCUtil.OptionsGenericSliderProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_MAX_FPS",
      description = Engine.Localize("PLATFORM_MAX_FPS_DESC") .. " Movement can feel off above 250 FPS.",
      profileVarName = "com_maxfps",
      lowValue = 0,
      highValue = 500,
      useIntegerDisplay = 1,
      widgetType = "slider",
    },
    properties = CoD.PCUtil.OptionsGenericSliderProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_SYNC_EVERY_FRAME",
      description = "PLATFORM_VSYNC_DESC",
      profileVarName = "r_vsync",
      widgetType = "checkbox",
    },
    properties = CoD.PCUtil.OptionsGenericCheckboxProperties,
  })
  table.insert(videoSettings, {
    models = {
      label = "PLATFORM_DRAW_FPS",
      description = "PLATFORM_DRAW_FPS_DESC",
      profileVarName = "com_drawFPS_PC",
      widgetType = "checkbox",
    },
    properties = CoD.PCUtil.OptionsGenericCheckboxProperties,
  })
  return videoSettings
end, true)
DataSources.OptionGraphicsVideo.getWidgetTypeForItem = function(list, dataItemModel, row)
  if dataItemModel then
    local widgetType = Engine.GetModelValue(Engine.GetModel(dataItemModel, "widgetType"))
    if widgetType == "dropdown" then
      return CoD.OptionDropdown
    elseif widgetType == "checkbox" then
      return CoD.StartMenu_Options_CheckBoxOption
    elseif widgetType == "slider" then
      return CoD.StartMenu_Options_SliderBar
    elseif widgetType == "spacer" then
      return CoD.VerticalListSpacer
    end
  end
  return nil
end

require("ui.uieditor.widgets.PC.StartMenu.GraphicsOptions.StartMenu_Options_PC_Graphics_Video")

DataSources.OptionGraphicsDetail = DataSourceHelpers.ListSetup("PC.OptionGraphicsDetail", function()
  local items = {}
  for _, setting in ipairs(BoiiiLodSettings) do
    local datasource = "BoiiiLod_" .. setting.dvar
    DataSources[datasource] = DataSourceHelpers.ListSetup("PC." .. datasource, function()
      local values = {}
      for _, option in ipairs(setting.options) do
        table.insert(values, { models = { value = option.value, valueDisplay = option.option } })
      end
      return values
    end, true)
    table.insert(items, {
      models = {
        label = setting.name,
        description = setting.description,
        profileVarName = setting.dvar,
        profileType = "function",
        getFunction = function()
          return getDvarOption(setting.dvar)
        end,
        setFunction = function(_, value)
          pendingDvars[setting.dvar] = value
        end,
        datasource = datasource,
        widgetType = "dropdown",
      },
      properties = CoD.PCUtil.OptionsGenericDropdownProperties,
    })
  end
  return items
end, true)
DataSources.OptionGraphicsDetail.getWidgetTypeForItem = DataSources.OptionGraphicsVideo.getWidgetTypeForItem

CoD.StartMenu_Options_PC_Graphics_Detail = InheritFrom(LUI.UIElement)
CoD.StartMenu_Options_PC_Graphics_Detail.new = function(menu, controller)
  local self = CoD.StartMenu_Options_PC_Graphics_Video.new(menu, controller)
  self.id = "StartMenu_Options_PC_Graphics_Detail"
  self.graphicsList:setDataSource("OptionGraphicsDetail")
  return self
end

DataSources.OptionGraphicsCategories = DataSourceHelpers.ListSetup("PC.OptionGraphicsCategories", function()
  local function tab(name, widget)
    return { models = { tabName = name, tabWidget = widget } }
  end
  return {
    { models = { tabIcon = CoD.buttonStrings.shoulderl }, properties = { m_mouseDisabled = true } },
    tab("PLATFORM_VIDEO_CAPS", "CoD.StartMenu_Options_PC_Graphics_Video"),
    tab("PLATFORM_ADVANCED_CAPS", "CoD.StartMenu_Options_PC_Graphics_Advanced"),
    tab("DETAIL", "CoD.StartMenu_Options_PC_Graphics_Detail"),
    tab("MENU_GAME_CAPS", "CoD.StartMenu_Options_PC_Graphics_Game"),
    { models = { tabIcon = CoD.buttonStrings.shoulderr }, properties = { m_mouseDisabled = true } },
  }
end, true)
