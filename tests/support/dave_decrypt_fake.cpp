#include "dave_decrypt_fake.hpp"

namespace maicord {

DaveDecryptFake g_dave_decrypt_fake;

DaveMediaResult voice_connection_dave_decrypt(VoiceConnection* connection, const VoiceReceivedPacket& packet,
                                              ConstSlice<u8> frame, Slice<u8> output, u64 now_ms) noexcept {
    if (g_dave_decrypt_fake.decrypt) return g_dave_decrypt_fake.decrypt(connection, packet, frame, output, now_ms);
    DaveMediaResult result{};
    result.error = DaveMediaError::not_ready;
    return result;
}

} // namespace maicord
