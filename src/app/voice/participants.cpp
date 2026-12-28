#include "maicord/app/voice/participants.hpp"
#include "maicord/core/heap_sort.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/scratch_pages.hpp"

namespace maicord {
namespace {
template <typename T> bool reserve(T*& data, u32& capacity, u32 count, u32 required) noexcept {
    if (required <= capacity) return true;
    constexpr u32 maximum = ~u32{0} / sizeof(T);
    if (required > maximum) return false;
    u32 next = capacity ? capacity : 4096 / sizeof(T);
    while (next < required) next = next > maximum / 2 ? maximum : next * 2;
    auto* replacement = static_cast<T*>(commit_pages(static_cast<usize>(next) * sizeof(T)));
    if (!replacement) return false;
    copy_bytes(replacement, data, count * static_cast<u32>(sizeof(T)));
    if (data) pages_release(data);
    data = replacement;
    capacity = next;
    return true;
}
template <typename T, typename Key>
u32 position(const T* items, u32 count, Key T::*field, Key key) noexcept {
    u32 first = 0, end = count;
    while (first < end) {
        const u32 middle = first + (end - first) / 2;
        if (items[middle].*field < key) first = middle + 1;
        else end = middle;
    }
    return first;
}
VoiceParticipant& ensure_user(VoiceParticipants& participants, u64 id) noexcept {
    const u32 at = position(participants.users, participants.user_count, &VoiceParticipant::user_id, id);
    if (at == participants.user_count || participants.users[at].user_id != id) {
        copy_bytes(participants.users + at + 1, participants.users + at,
                   (participants.user_count - at) * static_cast<u32>(sizeof(VoiceParticipant)));
        reset_value(&participants.users[at]);
        participants.users[at].user_id = id;
        ++participants.user_count;
    }
    return participants.users[at];
}
struct CountUsers {
    const VoiceParticipants* participants;
    u32 missing;
};
bool count_user(void* context, u64 id) noexcept {
    auto& count = *static_cast<CountUsers*>(context);
    if (!voice_participants_user(*count.participants, id).user_id) ++count.missing;
    return true;
}
bool connect_user(void* context, u64 id) noexcept {
    ensure_user(*static_cast<VoiceParticipants*>(context), id).connected = true;
    return true;
}
// Audio-only SSRC tables: one binding per announcing user (op 5). A repeated
// announcement of the same source keeps its revision; a new SSRC or user
// replaces the old binding and retires any displaced owner's binding.
VoiceParticipantsError update_source(VoiceParticipants& participants, const VoiceParticipantEvent& event) noexcept {
    const u32 ssrc = event.audio_ssrc;
    if (ssrc) {
        for (u32 i = 0; i != participants.source_count; ++i) {
            const auto& source = participants.sources[i];
            if (source.user_id == event.user_id && source.ssrc == ssrc &&
                source.kind == VoiceSourceKind::audio)
                return VoiceParticipantsError::none;
        }
        if (!reserve(participants.sources, participants.source_capacity, participants.source_count,
                     participants.source_count + 1))
            return VoiceParticipantsError::storage;
    }
    u32 keep = 0;
    for (u32 i = 0; i != participants.source_count; ++i) {
        const auto& source = participants.sources[i];
        const bool replace = source.user_id == event.user_id || (ssrc && source.ssrc == ssrc);
        if (!replace) participants.sources[keep++] = source;
    }
    participants.source_count = keep;
    if (ssrc) {
        participants.sources[participants.source_count++] = {event.user_id, ++participants.source_revision,
                                                             ssrc, ssrc, VoiceSourceKind::audio, true};
        heap_sort_shared(
            participants.sources, participants.source_count,
            [](const VoiceSsrcBinding& a, const VoiceSsrcBinding& b) noexcept { return a.ssrc < b.ssrc; });
    }
    return VoiceParticipantsError::none;
}
} // namespace
VoiceParticipant voice_participants_user(const VoiceParticipants& participants, u64 id) noexcept {
    const u32 at = position(participants.users, participants.user_count, &VoiceParticipant::user_id, id);
    return at < participants.user_count && participants.users[at].user_id == id ? participants.users[at]
                                                                                : VoiceParticipant{};
}
VoiceSsrcBinding voice_participants_source(const VoiceParticipants& participants, u32 ssrc) noexcept {
    const u32 at = position(participants.sources, participants.source_count, &VoiceSsrcBinding::ssrc, ssrc);
    return at < participants.source_count && participants.sources[at].ssrc == ssrc
               ? participants.sources[at]
               : VoiceSsrcBinding{};
}
VoiceParticipantsResult voice_participants_event(VoiceParticipants* participants, u64 generation, u8 opcode,
                                                 JsonValue data, Slice<u32> scratch,
                                                 u32 maximum_depth) noexcept {
    if (!generation) return {VoiceParticipantsError::invalid_input};
    if (participants->generation && participants->generation != generation)
        return {VoiceParticipantsError::stale_generation};
    VoiceParticipantEvent event{};
    const auto decoded = voice_decode_participant(opcode, data, scratch, maximum_depth, &event);
    if (!decoded.ok()) return {VoiceParticipantsError::decode, decoded};
    CountUsers count{participants};
    if (opcode == 11 && !voice_visit_participant_users(event, count_user, &count))
        return {VoiceParticipantsError::decode};
    const u32 extra = opcode == 11 ? count.missing
                                   : (event.user_id && opcode != 13 &&
                                              !voice_participants_user(*participants, event.user_id).user_id
                                          ? 1
                                          : 0);
    if (participants->user_count > ~u32{0} - extra ||
        !reserve(participants->users, participants->user_capacity, participants->user_count,
                 participants->user_count + extra))
        return {VoiceParticipantsError::storage};
    if (opcode == 11) {
        if (!voice_visit_participant_users(event, connect_user, participants))
            return {VoiceParticipantsError::decode};
    } else if (opcode == 13) {
        const u32 at = position(participants->users, participants->user_count, &VoiceParticipant::user_id,
                                event.user_id);
        if (at < participants->user_count && participants->users[at].user_id == event.user_id) {
            copy_bytes(participants->users + at, participants->users + at + 1,
                       (--participants->user_count - at) * static_cast<u32>(sizeof(VoiceParticipant)));
        }
        u32 keep = 0;
        for (u32 i = 0; i != participants->source_count; ++i)
            if (participants->sources[i].user_id != event.user_id)
                participants->sources[keep++] = participants->sources[i];
        participants->source_count = keep;
    } else if (event.user_id) {
        if (opcode == 5) {
            const auto error = update_source(*participants, event);
            if (error != VoiceParticipantsError::none) return {error};
        }
        auto& member = ensure_user(*participants, event.user_id);
        if (opcode == 5) member.speaking = event.value;
    }
    participants->generation = generation;
    return {};
}
void voice_participants_clear_sources(VoiceParticipants* participants) noexcept {
    participants->source_count = 0;
    for (u32 i = 0; i != participants->user_count; ++i) participants->users[i].speaking = 0;
}
void voice_participants_release(VoiceParticipants* participants) noexcept {
    if (participants->users) pages_release(participants->users);
    if (participants->sources) pages_release(participants->sources);
    reset_value(participants);
}
}
