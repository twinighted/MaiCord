#pragma once

#include "message_log.hpp"
#include "maicord/ui/chat/messages/text_presentation.hpp"

namespace maicord {

// Toggles the on-disk saved text shown for one deleted or edited message. Shared by the click handler
// (content_input.cpp) and the timeline regression test: looking up and changing the reveal state goes
// through here, then `refresh` rebuilds the text projection the next frame draws.
template <typename Refresh>
bool message_log_reveal_toggle(u64 message_id, Refresh&& refresh) noexcept {
    if (!message_id) return false;
    char buffer[kMessageLogRevealBytes];
    MessageLogLookup lookup{};
    if (!message_log_lookup(message_id, buffer, sizeof(buffer), &lookup) || !(lookup.deleted || lookup.edited) ||
        !lookup.bytes)
        return false;
    const MessageLogReveal& current = message_log_reveal();
    if (current.active && current.message_id == message_id)
        message_log_reveal_clear();
    else
        message_log_reveal_set(message_id, {buffer, lookup.bytes});
    return refresh();
}

}
