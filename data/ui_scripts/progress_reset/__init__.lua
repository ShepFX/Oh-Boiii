if Engine.GetCurrentMap() ~= "core_frontend" or type(game.resetprogress) ~= "function" then
  return
end

local WIPED = {
  [Enum.eModes.MODE_MULTIPLAYER] = "This wipes your Multiplayer rank, prestige, stats, weapon levels, camos, challenges and custom classes, plus your Cryptokeys, Black Market items, store items and COD Points. It can't be undone.",
  [Enum.eModes.MODE_ZOMBIES] = "This wipes your Zombies rank, prestige, stats, weapon levels, camos, challenges and Easter Egg progress, plus your GobbleGums, Liquid Divinium and Cookbook Distills. It can't be undone.",
}

-- The game's own Fresh Start, without the prestige it asks for and the contract progress it keeps
local function resetStats(controller, mode)
  local isMP = mode == Enum.eModes.MODE_MULTIPLAYER
  local suffix = isMP and "MP" or "ZM"
  local hero = isMP and Engine.GetFirstSelectedHeroLoadout(controller, Enum.CACType.CAC_TYPE_MP_PUBLIC)

  Engine.SetModelValue(Engine.CreateModel(Engine.GetGlobalModel(), "prestigeGameMode"), mode)
  Engine.ExecNow(controller, "PrestigeStatsResetAll " .. mode)
  Engine.ExecNow(controller, "RemoveLockedCamos" .. suffix)
  Engine.ExecNow(controller, "RemoveLockedReticles" .. suffix)
  if hero then
    CoD.PrestigeUtility.ResetToFirstSelectedCharacterLoadout(controller, hero.characterType, hero.loadoutSlot)
  end
  CoD.PrestigeUtility.ResetChallengeDatasources(controller)

  Engine.Exec(controller, "saveLoadout " .. mode)
  Engine.Exec(controller, "uploadstats " .. mode)
  Engine.Exec(controller, "savegamerprofilestats")
  -- There is no match left for the after action report to show
  CoD[isMP and "mpFreshStartPerformed" or "zmFreshStartPerformed"] = true
end

local function refreshMenus(controller)
  local root = Engine.GetModelForController(controller)
  local currency = Engine.CreateModel(root, "CryptoKeyProgress")
  Engine.SetModelValue(Engine.CreateModel(currency, "codPoints"), Engine.GetCoDPoints(controller))
  local tokens = Engine.CreateModel(root, "MegaChewTokens")
  Engine.SetModelValue(Engine.CreateModel(tokens, "remainingTokens"), Engine.GetZMVials(controller))
  if DataSources.GobbleGumDistills then
    DataSources.GobbleGumDistills.getModel(controller)
  end
  DataSources.PrestigeStats.getModel(controller)
end

CoD.OverlayUtility.AddSystemOverlay("ResetProgressConfirmation", {
  menuName = "SystemOverlay_Full",
  title = "RESET MY PROGRESS?",
  description = function()
    return WIPED[Engine.CurrentSessionMode()] or ""
  end,
  categoryType = CoD.OverlayUtility.OverlayTypes.GenericMessage,
  listDatasource = function()
    DataSources.ResetProgressConfirmationList = DataSourceHelpers.ListSetup("ResetProgressConfirmationList", function()
      return {
        {
          models = { displayText = "MENU_CANCEL_CAPS", disabled = false },
          properties = {
            -- Focused first, so a quick double press doesn't reset
            selectIndex = true,
            action = function(_, _, controller, _, menu)
              GoBack(menu, controller)
            end,
          },
        },
        {
          models = { displayText = "WIPE MY PROGRESS", disabled = false },
          properties = {
            action = function(_, _, controller, _, menu)
              local mode = Engine.CurrentSessionMode()
              if
                not WIPED[mode]
                or not Engine.IsStableStatsBufferInitialized(controller)
                or not game.resetprogress(controller, mode == Enum.eModes.MODE_ZOMBIES)
              then
                LuaUtils.UI_ShowErrorMessageDialog(
                  controller,
                  "Your progress was not reset. If you didn't cancel it, wait for your stats to load and try again."
                )
                return
              end
              resetStats(controller, mode)
              refreshMenus(controller)
              GoBack(menu, controller)
              CoD.OverlayUtility.ShowToast(
                "DefaultState",
                "PROGRESS RESET",
                mode == Enum.eModes.MODE_ZOMBIES and "Zombies starts from level 1" or "Multiplayer starts from level 1"
              )
            end,
          },
        },
      }
    end, true)
    return "ResetProgressConfirmationList"
  end,
})
