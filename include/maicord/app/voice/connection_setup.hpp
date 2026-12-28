#pragma once

#include "maicord/platform/crypto/secure_buffer.hpp"
#include "maicord/protocol/gateway/voice.hpp"

namespace maicord {

enum class VoiceSetupPhase : u8 { idle, awaiting_events, credentials_ready };
enum class VoiceSetupResult : u8 {
    ignored,
    updated,
    credentials_ready,
    disconnected,
    invalid_input,
    storage_failed
};

// One account worker owns this object. Do not copy it or send it to the UI.
// The login session and server credentials live only in secure buffers, erased on release.
struct VoiceConnectionSetup {
    SecureBuffer login_session;
    SecureBuffer server_credentials;
    u64 user_id, guild_id, channel_id;
    u64 generation, state_deadline_ms;
    u32 token_bytes, endpoint_bytes;
    u32 flags, present_flags;
    VoiceSetupPhase phase;
    bool has_state;
    // Stage channel: DAVE stays optional (protocol version 0 is accepted at
    // Session Description); every other call requires DAVE.
    bool stage;
};

// Fresh READY binding invalidates the previous call. Resuming the same Gateway
// session must not call bind. A zero-initialized owner requires release at teardown.
VoiceSetupResult voice_setup_bind_utf8(VoiceConnectionSetup* setup, u64 user_id,
                                       const Utf8View& session) noexcept;
// Call only for a serialized, submitted Opcode 4 join/move request. Mute/deafen
// changes in the same channel do not begin another negotiation. The Gateway has no
// request ID for guild server events; generation tags cannot disambiguate
// overlapping on-wire joins. The worker must serialize those requests. Incoming
// event strings must borrow the receive document, not this owner's storage.
bool voice_setup_begin(VoiceConnectionSetup* setup, u64 guild_id, u64 channel_id, u64 now_ms) noexcept;
void voice_setup_leave(VoiceConnectionSetup* setup) noexcept;
void voice_setup_release(VoiceConnectionSetup* setup) noexcept;
VoiceSetupResult voice_setup_state(VoiceConnectionSetup* setup, const GatewayVoiceState& event) noexcept;
VoiceSetupResult voice_setup_server(VoiceConnectionSetup* setup, const GatewayVoiceServer& event) noexcept;
bool voice_setup_current(const VoiceConnectionSetup& setup, u64 generation) noexcept;

struct VoiceSetupCredentials {
    u64 generation, server_id, channel_id, user_id;
    Utf8View session, token, endpoint;
    bool stage;  // Stage channel call (DAVE optional).
};
// Views expire on the next mutating call. Consume them on the owning worker;
// async transport completions carry only generation, never borrowed pointers.
bool voice_setup_credentials(const VoiceConnectionSetup& setup, VoiceSetupCredentials* output) noexcept;

}
