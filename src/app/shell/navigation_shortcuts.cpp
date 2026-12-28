#include "maicord/app/shell/navigation_shortcuts.hpp"
#include "maicord/ui/layout/list_navigation.hpp"
#include "maicord/ui/shell/navigation_view.hpp"

namespace maicord {
namespace {

template <typename Row> u32 selected_row(const Row* rows, u32 count, u64 id) noexcept {
    for (u32 i = 0; i < count; ++i)
        if (rows[i].id == id) return i;
    return kUiListNoSelection;
}
struct FocusCandidates {
    const NavigationView* view;
    bool guild;
};
bool focus_eligible(void* opaque, u32 index) noexcept {
    const auto& candidates = *static_cast<FocusCandidates*>(opaque);
    if (candidates.guild) {
        if (index == 0) return true;
        // Rail focus visits what the rail shows: folder headers and expanded members.
        const auto& row = candidates.view->guild_rows[index - 1];
        return row.id && !row.unavailable && !guild_view_row_hidden(row);
    }
    const auto& row = candidates.view->channel_rows[index];
    // Category controls participate in focus/context access.
    return row.id && (row.selectable || row.type == 4);
}
// The list index (the guild rail's home entry is index 0) of `id`, else home or none.
u32 current_index(const NavigationView& view, bool guild, u32 rows, u64 id) noexcept {
    const u32 found = guild ? selected_row(view.guild_rows, rows, id) : selected_row(view.channel_rows, rows, id);
    if (found != kUiListNoSelection) return found + (guild ? 1u : 0u);
    return guild && !id ? 0 : kUiListNoSelection;
}
NavigationTarget target_at(const NavigationView& view, bool guild, u32 index) noexcept {
    if (index == kUiListNoSelection) return {};
    if (guild && !index) return {0, 0, false, true};
    const u32 source = index - (guild ? 1u : 0u);
    return {guild ? view.guild_rows[source].id : view.channel_rows[source].id, source, guild, false};
}

}

NavigationTarget navigation_focus_target(const NavigationView& view, bool guild, u64 focused_id,
                                         UiListMove move) noexcept {
    const u32 rows = guild ? view.guild_count : view.channel_count;
    FocusCandidates candidates{&view, guild};
    return target_at(view, guild,
                     ui_list_move(rows + (guild ? 1u : 0u), current_index(view, guild, rows, focused_id), move,
                                  focus_eligible, &candidates));
}

}
