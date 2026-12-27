#include <std_include.hpp>

#include <loader/component_loader.hpp>

#include <game/impl/mixer/mixer.hpp>
#include <game/impl/voice/voice.hpp>

#include <steam/voice.hpp>

#include <utils/hook.hpp>

namespace voice {
using namespace game::mixer;
using namespace game::voice;

utils::hook::detour incoming_voice_data_hook;

int32_t
incoming_voice_data_stub(const game::ControllerIndex_t controller_index,
                         game::lobby::session::LobbySession *lobby_session,
                         const game::XUID xuid, uint8_t *data,
                         const int32_t size) {
  steam::voice::SetSpeaker(xuid);
  const int32_t result = incoming_voice_data_hook.invoke<int32_t>(
      controller_index, lobby_session, xuid, data, size);
  steam::voice::SetSpeaker(0);
  return result;
}

inline void expand_wave_info_pool() {
  utils::hook::jump(Mixer_GetMuteState, Mixer_GetMuteState_Impl);
  utils::hook::jump(Mixer_GetRecordLevel, Mixer_GetRecordLevel_Impl);
  utils::hook::jump(Mixer_InitWaveInLineInfo, Mixer_InitWaveInLineInfo_Impl);
  utils::hook::jump(Mixer_RestoreWaveInMuteStates,
                    Mixer_RestoreWaveInMuteStates_Impl);
  utils::hook::jump(Mixer_RestoreWaveInRecordLevels,
                    Mixer_RestoreWaveInRecordLevels_Impl);
  utils::hook::jump(Mixer_SetWaveInMuteStates, Mixer_SetWaveInMuteStates_Impl);
  utils::hook::jump(Mixer_SetWaveInRecordLevels,
                    Mixer_SetWaveInRecordLevels_Impl);
  utils::hook::jump(Voice_Shutdown, Voice_Shutdown_Impl);
}

class component final : public generic_component {
  DEFINE_COMPONENT_NAME("voice");

public:
  void post_unpack() override {
    expand_wave_info_pool();
    if (game::is_client()) {
      incoming_voice_data_hook.create(Voice_IncomingVoiceData_Platform.get(),
                                      incoming_voice_data_stub);
    }
  }
};
} // namespace voice
REGISTER_COMPONENT(voice::component);
