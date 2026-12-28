#pragma once

#include "maicord/protocol/gateway/commands.hpp"
#include "maicord/protocol/gateway/endpoint.hpp"
#include "maicord/protocol/gateway/payload.hpp"
#include "maicord/protocol/voice/media_events.hpp"

namespace maicord {
struct GatewayEventDecodeResult;
// VOICE_SERVER_UPDATE supplies an authority, not a URL. Some voice servers add a
// routing path ("host:443/route"), which the WebSocket target keeps; a query or
// fragment is invalid. Ports 80/443 are normalized to secure port 443.
GatewayEndpointError voice_gateway_endpoint(Utf8View server, GatewayEndpoint* output) noexcept;

struct VoiceGatewayEnvelope {
    JsonValue data;
    u16 sequence;
    u8 opcode;
    bool has_sequence;
};
// Voice uses "seq", not the main Gateway's "s". Both zero and wraparound
// values are significant. Results borrow the input and publish only on success.
GatewayDecodeResult voice_gateway_decode_json(Utf8View input, Slice<u32> scratch, u32 maximum_depth,
                                              VoiceGatewayEnvelope* output) noexcept;
GatewayEventDecodeResult voice_gateway_decode_heartbeat_ack(JsonValue data, Slice<u32> scratch,
    u32 maximum_depth, u64* nonce) noexcept;
struct VoiceGatewayBinary {
    ConstSlice<u8> data;
    u16 sequence;
    u8 opcode;
};
// Server binary frames: big-endian uint16 sequence, uint8 opcode, payload.
bool voice_gateway_decode_binary(ConstSlice<u8> input, VoiceGatewayBinary* output) noexcept;

struct VoiceGatewaySession {
    u64 server_id, channel_id;
    Utf8View session_id, token;
};
struct VoiceGatewayIdentify {
    VoiceGatewaySession session;
    u64 user_id;
    u16 max_dave_protocol_version;
};
struct VoiceGatewaySelectProtocol {
    Utf8View address;
    u16 port;
    u32 mode;
};
// Lowercase 8-4-4-4-12 UUID text; one per RTC connection (call join).
inline constexpr u32 kVoiceRtcConnectionIdBytes = 36;
struct VoiceSelectProtocolMedia {
    VoiceGatewaySelectProtocol transport;
    Utf8View rtc_connection_id;
};
// {"op":1,"d":{"protocol":"udp","data":{address,port,mode},address,port,mode,
//  "codecs":[opus],"rtc_connection_id":"...","experiments":[]}}: the transport
// fields sit beside "data" as well. Measures before writing; any error leaves
// output unchanged; null/zero output is a size query.
GatewayCommandWriteResult voice_gateway_write_select_protocol_media(const VoiceSelectProtocolMedia& selection,
                                                                    Slice<u8> output) noexcept;
// These writers measure before writing and leave all output unchanged on error.
// A null/zero output is a size query. Input strings must not alias the output.
// Advertised capabilities must come from implemented transport support; these
// codecs alone do not provide DAVE or a media connection.
GatewayCommandWriteResult voice_gateway_write_identify(const VoiceGatewayIdentify& identify,
                                                       Slice<u8> output) noexcept;
GatewayCommandWriteResult voice_gateway_write_resume(const VoiceGatewaySession& session, i32 sequence_ack,
                                                     Slice<u8> output) noexcept;
GatewayCommandWriteResult voice_gateway_write_heartbeat(u64 nonce, i32 sequence_ack,
                                                        Slice<u8> output) noexcept;

// flags: bit 0 microphone, bit 1 soundshare, bit 2 priority.
GatewayCommandWriteResult voice_gateway_write_speaking(u32 flags, u32 ssrc, Slice<u8> output) noexcept;

enum class VoiceCloseAction : u8 {
    stop,
    resume,          // Same session: Resume (op 7) with the last sequence.
    reconnect_fresh, // Same credentials: new socket and Identify.
};
// close_code zero means the transport ended without a close frame.
VoiceCloseAction voice_gateway_close_action(u16 close_code) noexcept;
} // namespace maicord
