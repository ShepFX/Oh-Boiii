if Engine.GetCurrentMap() ~= "core_frontend" then
  return
end

if not __online_count_originals then
  __online_count_originals = {
    FE3dTitleNumberNew = CoD.FE_3dTitleNumber and CoD.FE_3dTitleNumber.new,
  }
end
local original = __online_count_originals

-- There's no global stats service behind the stock counts, so use the players on
-- the listed servers. The client looks for those by itself.
Engine.GetPlayerGroupCount = function(groupKey)
  return tostring(game.getserverplayers((groupKey or ""):match("^online/(%a+)$") or ""))
end

-- Stock FE_3dTitleNumber hides itself (alpha 0) whenever IsLAN(), IsGameLobby(),
-- or the groupCountsVisible dvar isn't set. Keep it visible online now that
-- the number behind it is real, but stay hidden in LAN/offline mode.
if original.FE3dTitleNumberNew then
  CoD.FE_3dTitleNumber.new = function(menu, controller)
    local self = original.FE3dTitleNumberNew(menu, controller)
    if not self or not self.clipsPerState then
      return self
    end

    local function forceVisibleClip(hiddenClip)
      return function(...)
        if IsLAN() then
          return hiddenClip(...)
        end
        self:setupElementClipCounter(2)
        self.FELabelSubHeadingA0:completeAnimation()
        self.FELabelSubHeadingA0:setAlpha(1)
        self.clipFinished(self.FELabelSubHeadingA0, {})
        self.FE3dTitleNumberGames0:completeAnimation()
        self.FE3dTitleNumberGames0:setAlpha(1)
        self.clipFinished(self.FE3dTitleNumberGames0, {})
      end
    end

    for _, stateName in ipairs({ "Hidden", "Hidden2", "Hidden3" }) do
      local state = self.clipsPerState[stateName]
      if state and state.DefaultClip then
        state.DefaultClip = forceVisibleClip(state.DefaultClip)
      end
    end

    return self
  end
end
