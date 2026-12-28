#pragma once
#include "maicord/protocol/gateway/events.hpp"

namespace maicord {
enum class VoiceSourceKind : u8 { audio };
struct VoiceParticipantEvent {
    JsonIndexedDocument document;
    JsonValue users;
    u64 user_id;
    u32 audio_ssrc, value, maximum_depth;
    u8 opcode;
};
// Decode server opcodes 5, 11, 13, 18 and 20. Full validation precedes
// publishing output or visiting consumers. Document/array views borrow input
// and caller structural scratch. Unknown fields remain forward-compatible.
// Speaking permits a missing user_id (self/legacy echo), never a malformed ID.
GatewayEventDecodeResult voice_decode_participant(u8 opcode, JsonValue data, Slice<u32> scratch,
                                                  u32 maximum_depth,
                                                  VoiceParticipantEvent* output) noexcept;
using VoiceParticipantVisitor = bool (*)(void*, u64) noexcept;
bool voice_visit_participant_users(const VoiceParticipantEvent& event, VoiceParticipantVisitor visitor,
                                   void* context) noexcept;
} // namespace maicord
