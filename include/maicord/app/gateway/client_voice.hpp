#pragma once
#include "maicord/app/gateway/voice_control.hpp"

namespace maicord {

enum class VoiceSocketPhase : u8;
enum class VoiceConnectionError : u8;
enum class VoiceUdpPhase : u8;
enum class VoiceUdpError : u8;
inline constexpr u32 kGatewayVoiceSpeakingUsers = 16;
// The step of the voice heartbeat round trip that the voice panel shows.
enum class VoiceRoundTrip : u8 { unknown, good, fair, poor };
constexpr VoiceRoundTrip voice_round_trip_step(u32 milliseconds) noexcept {
    return !milliseconds        ? VoiceRoundTrip::unknown
           : milliseconds < 150 ? VoiceRoundTrip::good
           : milliseconds < 300 ? VoiceRoundTrip::fair
                                : VoiceRoundTrip::poor;
}
struct GatewayClientVoiceSnapshot {
    u64 user_id, guild_id, channel_id, generation;
    u32 flags, present_flags;
    VoiceSetupPhase phase;
    GatewayVoiceError error;
    bool awaiting_acknowledgement;
    VoiceSocketPhase socket_phase;
    VoiceConnectionError connection_error;
    bool identify_submitted;
    u16 voice_close_code;
    VoiceUdpPhase udp_phase;
    VoiceUdpError udp_error;
    // The microphone sends voice now (VoiceAudioStatus::transmitting), and the round trip. The two fill the padding.
    bool transmitting;
    VoiceRoundTrip round_trip;
    // Remote users currently heard speaking (received audio energy, or packet
    // activity with op 5 flags while deafened), sorted by ID.
    u32 speaking_count;
    u64 speaking_users[kGatewayVoiceSpeakingUsers];
    constexpr bool operator==(const GatewayClientVoiceSnapshot&) const noexcept = default;
};
static_assert(sizeof(GatewayClientVoiceSnapshot) == 184); // Crosses the account module ABI.
// The channel of the live call, guild or DM (guild 0), or 0 when there is none.
constexpr u64 gateway_voice_call_channel(const GatewayClientVoiceSnapshot& voice) noexcept {
    return voice.phase != VoiceSetupPhase::idle && voice.error == GatewayVoiceError::none ? voice.channel_id : 0;
}
// True while the voice worker lists the user among the call's speakers: it
// does as soon as it sends speech.
constexpr bool gateway_voice_self_speaking(const GatewayClientVoiceSnapshot& voice) noexcept {
    for (u32 i = 0; voice.user_id && i < voice.speaking_count && i < kGatewayVoiceSpeakingUsers; ++i)
        if (voice.speaking_users[i] == voice.user_id) return true;
    return false;
}

}
