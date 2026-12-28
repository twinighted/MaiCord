#include "maicord/ui/guild/rail_scene.hpp"
#include "maicord/core/deadline.hpp"
#include "maicord/core/memory.hpp"
#include "maicord/core/scratch_pages.hpp"
#include "maicord/ui/layout/widget_scroll.hpp"
#include "maicord/ui/layout/list_navigation.hpp"
#include "maicord/ui/layout/virtual_list.hpp"
#include "maicord/ui/core/widget_storage.hpp"

namespace maicord {
namespace {

inline constexpr u32 kGuildRailRootWidgetId = 1;
inline constexpr u32 kGuildRailSpacerWidgetId = 2;
// Row widgets use source index + 3.
// Rows: the small tiles (kGuildRailSmallTileExtent) one gap apart, or in the touch shell's rail Discord's 48-DIP tiles 12 apart
// (GuildRailScene::touch_tile). The list starts one gap below the separator.
#if defined(MAICORD_TOUCH_SHELL)
float row_extent(const GuildRailScene& scene) noexcept {
    return scene.touch_tile > 0 ? scene.touch_tile : kUiGuildRailTileExtent;
}
float row_gap(const GuildRailScene& scene) noexcept {
    return scene.touch_tile > 0 ? kUiTouchGuildRailGap : kGuildRailRowGapDips;
}
#else
constexpr float row_extent(const GuildRailScene&) noexcept { return kGuildRailSmallTileExtent; }
constexpr float row_gap(const GuildRailScene&) noexcept { return kGuildRailRowGapDips; }
#endif
float row_stride(const GuildRailScene& scene) noexcept { return row_extent(scene) + row_gap(scene); }
// Folder expand/collapse: 150 ms CSS ease-out on member row extent.
inline constexpr UiMotionStyle kFolderMotion{150, UiMotionCurve::css_ease_out};

GuildRailSceneResult scene_error(const GuildRailScene* scene, GuildRailSceneError error) noexcept {
    return GuildRailSceneResult{error, scene->first, scene->count, scene->scroll_dips, false};
}

// Rows are centred across whatever thickness the theme gives the rail; along the top they run left to right.
UiLayoutStyle row_style(const GuildRailScene& scene, float reveal) noexcept {
    UiLayoutStyle style = ui_layout_style();
    if (guild_rail_scene_horizontal(scene)) {
        style.width = ui_layout_fixed(row_extent(scene) * reveal);
        style.height = ui_layout_fixed(row_extent(scene));
        style.vertical_alignment = UiLayoutAlignment::center;
        style.margin.right = row_gap(scene) * reveal;
        return style;
    }
    style.width = ui_layout_fixed(row_extent(scene));
    style.height = ui_layout_fixed(row_extent(scene) * reveal);
    style.horizontal_alignment = UiLayoutAlignment::center;
    style.margin.bottom = row_gap(scene) * reveal;
    return style;
}

// The list's viewport: a vertical stack, or along the top a horizontal one scrolling sideways.
UiLayoutStyle root_style(const GuildRailScene& scene) noexcept {
    UiLayoutStyle style = ui_layout_scroll_root_style();
    if (guild_rail_scene_horizontal(scene)) {
        style.flow = UiLayoutFlow::horizontal;
        style.flags =
            static_cast<u16>((style.flags & ~ui_layout_node_scroll_vertical) | ui_layout_node_scroll_horizontal);
    }
    return style;
}

// The filler before the first materialized row, `extent` along the list.
UiLayoutStyle spacer_style(const GuildRailScene& scene, float extent) noexcept {
    UiLayoutStyle style = ui_layout_spacer_style(extent);
    if (guild_rail_scene_horizontal(scene)) {
        style.width = ui_layout_fixed(extent);
        style.height = ui_layout_fill();
        style.horizontal_alignment = UiLayoutAlignment::start;
    }
    return style;
}

UiPoint scroll_point(const GuildRailScene& scene, float scroll) noexcept {
    return guild_rail_scene_horizontal(scene) ? UiPoint{scroll, 0.0f} : UiPoint{0.0f, scroll};
}

// The extent of `viewport` along the list.
float viewport_extent(const GuildRailScene& scene, const UiRect& viewport) noexcept {
    return guild_rail_scene_horizontal(scene) ? ui_rect_width(viewport) : ui_rect_height(viewport);
}

const UiMotionTransition* folder_slot(const GuildRailScene& scene, u64 folder_id) noexcept {
    for (const auto& slot : scene.folder_motion)
        if (slot.scope.owner == folder_id && folder_id) return &slot;
    return nullptr;
}

// Settled extents use only the view; the scene adds running transitions.
float reveal_of(const GuildRailScene& scene, const GuildViewRow& row) noexcept {
    if (row.folder_role != GuildFolderRole::member) return 1.0f;
    if (const auto* slot = folder_slot(scene, row.folder_id); slot && slot->active) return slot->value;
    return row.folder_expanded ? 1.0f : 0.0f;
}

float content_height(const GuildRailScene& scene, const NavigationView* view) noexcept {
    if (!view) return 0.0f;
    float height = row_gap(scene);
    for (u32 i = 0; i < view->guild_count; ++i)
        height += reveal_of(scene, view->guild_rows[i]) * row_stride(scene);
    return height;
}

// Content-space top of a source row, plus its stride.
float row_top(const GuildRailScene& scene, const NavigationView& view, u32 index) noexcept {
    float top = row_gap(scene);
    for (u32 i = 0; i < index && i < view.guild_count; ++i)
        top += reveal_of(scene, view.guild_rows[i]) * row_stride(scene);
    return top;
}

struct VisibleRange {
    u32 first, count;
    float spacer;
};
VisibleRange visible_range(const GuildRailScene& scene, const NavigationView& view, float scroll,
                           float height) noexcept {
    const float stride = row_stride(scene), inset = row_gap(scene);
    VisibleRange range{0, 0, inset};
    const float low = scroll - 2 * stride, high = scroll + height + 2 * stride;
    float top = inset;
    bool started = false;
    for (u32 i = 0; i < view.guild_count; ++i) {
        const float row = reveal_of(scene, view.guild_rows[i]) * stride;
        if (row > 0 && top + row > low && top < high) {
            if (!started) {
                started = true;
                range.first = i;
                range.spacer = top;
            }
            ++range.count;
        } else if (started && top >= high) {
            break;
        }
        top += row;
    }
    return range;
}

// Materialized rows skip zero-extent (collapsed) members.
template <typename Visit> void each_visible(const GuildRailScene& scene, const NavigationView& view,
                                            VisibleRange range, Visit visit) noexcept {
    u32 local = 0;
    for (u32 i = range.first; i < view.guild_count && local < range.count; ++i)
        if (reveal_of(scene, view.guild_rows[i]) > 0) visit(local++, i);
}

void clear_materialization(GuildRailScene* scene) noexcept {
    ui_widget_manager_reset(&scene->widgets);
    scene->root = ui_widget_invalid_handle();
    scene->add_button = ui_widget_invalid_handle();
    scene->first = 0;
    scene->count = 0;
    scene->active = false;
}

GuildRailSceneResult rebuild_failed(GuildRailScene* scene, GuildRailSceneError error) noexcept {
    clear_materialization(scene);
    return scene_error(scene, error);
}

u64 focused_guild(const GuildRailScene& scene) noexcept {
    const GuildRailRowWidget* focused = guild_rail_scene_resolve(scene, scene.widgets.focused);
    return focused ? focused->view.id : scene.focused_guild_id;
}

bool materialization_matches(const GuildRailScene& scene, const NavigationView& view,
                             VisibleRange range) noexcept {
    if (!scene.active || scene.first != range.first || scene.count != range.count ||
        scene.spacer_height != range.spacer)
        return false;
    bool matches = true;
    each_visible(scene, view, range, [&](u32 local, u32 index) noexcept {
        const GuildRailRowWidget& retained = scene.rows[local];
        const GuildViewRow& source = view.guild_rows[index];
        matches = matches && retained.source_index == index && retained.view.id == source.id &&
                  retained.view.generation == source.generation &&
                  retained.reveal == reveal_of(scene, source);
    });
    return matches;
}

u16 row_flags(const GuildViewRow& source) noexcept {
    return static_cast<u16>(ui_widget_enabled | ui_widget_hit_test |
                            (!source.unavailable ? ui_widget_focusable : 0));
}

bool view_row_equal(const GuildViewRow& a, const GuildViewRow& b) noexcept {
    return a.id == b.id && a.revision == b.revision && a.mention_count == b.mention_count &&
           a.generation == b.generation && a.selected == b.selected && a.unavailable == b.unavailable &&
           a.unread == b.unread && a.has_icon == b.has_icon && a.muted == b.muted && a.folder_id == b.folder_id &&
           a.folder_color == b.folder_color && a.folder_size == b.folder_size && a.folder_index == b.folder_index &&
           a.folder_role == b.folder_role && a.folder_expanded == b.folder_expanded && a.avatar_shape == b.avatar_shape;
}

// Copies the rows whose source changed; true when any materialized row changed (a redraw is due).
bool update_retained_rows(GuildRailScene* scene, const NavigationView& view, VisibleRange range) noexcept {
    bool changed = false;
    each_visible(*scene, view, range, [&](u32 local, u32 index) noexcept {
        GuildRailRowWidget& retained = scene->rows[local];
        const GuildViewRow& source = view.guild_rows[index];
        const float reveal = reveal_of(*scene, source);
        if (retained.source_index == index && retained.reveal == reveal && view_row_equal(retained.view, source))
            return;
        changed = true;
        retained.view = source;
        retained.source_index = index;
        retained.reveal = reveal;
        UiWidget* widget = ui_widget_manager_resolve(&scene->widgets, retained.widget);
        if (widget) widget->flags = row_flags(source);
        if (source.unavailable && ui_widget_handle_equal(scene->widgets.focused, retained.widget)) {
            ui_widget_manager_focus(&scene->widgets, ui_widget_invalid_handle());
            scene->focused_guild_id = 0;
        }
    });
    return changed;
}

GuildRailHit hit_of(const GuildRailRowWidget& row) noexcept {
    const bool folder = row.view.folder_role == GuildFolderRole::header;
    const bool conversation = row.view.folder_role == GuildFolderRole::conversation;
    return {row.view.id, row.widget, row.source_index, !row.view.unavailable && !folder && !conversation, folder,
            false, conversation};
}

} // namespace

bool guild_rail_scene_initialize(GuildRailScene* scene, Slice<GuildRailRowWidget> row_storage,
                                 Slice<UiWidget> widget_storage,
                                 Slice<UiLayoutNode> layout_storage) noexcept {
    reset_value<GuildRailScene>(scene);
    scene->rows = row_storage;
    scene->root = ui_widget_invalid_handle();
    return ui_widget_manager_initialize(&scene->widgets, widget_storage, layout_storage);
}

// The full rebuild keeps its indicator snapshot (about 10 KB) off the frame of the no-change paths.
__declspec(noinline) GuildRailSceneResult materialize(GuildRailScene* scene, const NavigationView* view,
                                                     const UiRect& viewport, float scroll, float height,
                                                     VisibleRange range) noexcept {
    u64 restore_focus = focused_guild(*scene);
    if (restore_focus == 0) restore_focus = view->selected_guild_id;
    // Indicator motion belongs to a guild, not a widget slot. The snapshot (about 8 KB) stays uninitialized: the
    // row loop below reads only the `kept` entries written here.
    struct Snapshot {
        union { GuildRailIndicator indicators[64]; };
        Snapshot() noexcept {}
    } snapshot;
    u64 indicator_ids[64];
    const u32 kept = minimum<u32>(scene->active ? scene->count : 0, 64);
    for (u32 i = 0; i < kept; ++i) {
        snapshot.indicators[i] = scene->rows[i].indicator;
        indicator_ids[i] = scene->rows[i].view.id;
    }
    ui_widget_manager_reset(&scene->widgets);
    const UiWidgetResult root = ui_widget_manager_add_keyed(
        &scene->widgets, ui_widget_invalid_handle(), kGuildRailRootWidgetId, UiWidgetKind::scroll_view,
        ui_widget_enabled, "GuildRail", root_style(*scene));
    if (!root.ok()) return rebuild_failed(scene, GuildRailSceneError::widget);
    scene->root = root.handle;
    const UiWidgetResult spacer = ui_widget_manager_add_keyed(
        &scene->widgets, root.handle, kGuildRailSpacerWidgetId, UiWidgetKind::container, ui_widget_enabled,
        "TopInset", spacer_style(*scene, range.spacer));
    if (!spacer.ok())
        return rebuild_failed(scene, GuildRailSceneError::widget);
    bool added_all = true;
    each_visible(*scene, *view, range, [&](u32 local, u32 index) noexcept {
        if (!added_all) return;
        const GuildViewRow& source = view->guild_rows[index];
        const float reveal = reveal_of(*scene, source);
        const u32 widget_id = index + 3;
        const UiWidgetResult added = ui_widget_manager_add_keyed(
            &scene->widgets, root.handle, widget_id, UiWidgetKind::button, row_flags(source), "GuildRow",
            row_style(*scene, reveal));
        if (!added.ok()) {
            added_all = false;
            return;
        }
        GuildRailIndicator indicator{};
        for (u32 k = 0; k < kept; ++k)
            if (indicator_ids[k] == source.id) copy_value(&indicator, snapshot.indicators[k]);
        scene->rows[local] = GuildRailRowWidget{source, added.handle, index, indicator, reveal};
    });
    if (!added_all) return rebuild_failed(scene, GuildRailSceneError::widget);
    // No "Add a server" tile: server creation is gone.
    scene->add_button = ui_widget_invalid_handle();
    if (!ui_widget_manager_set_scroll(&scene->widgets, root.handle, scroll_point(*scene, scroll)) ||
        !ui_widget_manager_layout_rectangle(&scene->widgets, viewport).ok())
        return rebuild_failed(scene, GuildRailSceneError::layout);

    scene->viewport = viewport;
    scene->source_rows = view->guild_rows;
    scene->source_revision = view->guild_revision;
    scene->source_count = view->guild_count;
    scene->content_height = height;
    scene->scroll_dips = scroll;
    scene->first = range.first;
    scene->count = range.count;
    scene->spacer_height = range.spacer;
    scene->focused_guild_id = restore_focus;
    scene->active = true;
    saturating_increment(scene->rebuilds);
    saturating_increment(scene->layout_passes);
    if (restore_focus != 0) guild_rail_scene_focus_guild(scene, restore_focus);
    return GuildRailSceneResult{GuildRailSceneError::none, range.first, range.count, scroll, true};
}

GuildRailSceneResult guild_rail_scene_update(GuildRailScene* scene, const NavigationView* view,
                                             const UiRect& viewport, float requested_scroll_dips) noexcept {
    if (!ui_rect_valid_or_empty(viewport) || !ui_coordinate_valid(requested_scroll_dips))
        return scene_error(scene, GuildRailSceneError::invalid_input);
    if (!view || !ui_rect_has_area(viewport)) {
        const bool materialized =
            scene->active || scene->count != 0 || scene->widgets.count != 0 || scene->root.generation != 0;
        const bool changed = materialized || !ui_rect_equal(scene->viewport, viewport);
        if (materialized) clear_materialization(scene);
        scene->viewport = viewport;
        scene->source_rows = view ? view->guild_rows : nullptr;
        scene->source_revision = view ? view->guild_revision : 0;
        scene->source_count = view ? view->guild_count : 0;
        scene->content_height = content_height(*scene, view);
        scene->scroll_dips = 0.0f;
        if (!view) scene->focused_guild_id = 0;
        return GuildRailSceneResult{GuildRailSceneError::none, 0, 0, 0.0f, changed};
    }

    const bool source_changed = scene->source_rows != view->guild_rows ||
                                scene->source_revision != view->guild_revision ||
                                scene->source_count != view->guild_count;
    // Folder transitions change extents without a source revision.
    const float height = content_height(*scene, view);
    const float extent = viewport_extent(*scene, viewport);
    const float maximum_scroll = height > extent ? height - extent : 0.0f;
    const float scroll = minimum(maximum(requested_scroll_dips, 0.0f), maximum_scroll);
    if (!source_changed && scene->active && ui_rect_equal(scene->viewport, viewport) &&
        scene->scroll_dips == scroll && scene->content_height == height)
        return GuildRailSceneResult{GuildRailSceneError::none, scene->first, scene->count, scroll, false};

    VisibleRange range = visible_range(*scene, *view, scroll, extent);
    if (range.count > scene->rows.count &&
        (!scene->row_storage || !ui_virtual_row_storage_grow(scene->row_storage, range.count)))
        return scene_error(scene, GuildRailSceneError::capacity);
    if (scene->row_storage)
        scene->rows = ui_virtual_row_storage_rows<GuildRailRowWidget>(*scene->row_storage);
    // The root, its spacer and one button a row.
    if (range.count > scene->rows.count || !ui_widget_manager_reserve(&scene->widgets, 2 + range.count))
        return scene_error(scene, GuildRailSceneError::capacity);

    if (materialization_matches(*scene, *view, range)) {
        const bool geometry_changed = !ui_rect_equal(scene->viewport, viewport) || scene->scroll_dips != scroll;
        const bool data_changed = update_retained_rows(scene, *view, range);
        if (geometry_changed) {
            // Only materialize() writes layout specifications, so the measured sizes are current.
            if (!ui_widget_manager_set_scroll(&scene->widgets, scene->root, scroll_point(*scene, scroll)) ||
                !ui_widget_manager_layout_rectangle(&scene->widgets, viewport, true).ok())
                return scene_error(scene, GuildRailSceneError::layout);
            saturating_increment(scene->layout_passes);
        }
        scene->viewport = viewport;
        scene->source_rows = view->guild_rows;
        scene->source_revision = view->guild_revision;
        scene->source_count = view->guild_count;
        scene->content_height = height;
        scene->scroll_dips = scroll;
        saturating_increment_if(data_changed, scene->data_updates);
        // Redraw only on a visible change: an off-screen server's data or selection changing needs no frame.
        return GuildRailSceneResult{GuildRailSceneError::none, range.first, range.count, scroll,
                                    data_changed || geometry_changed};
    }

    return materialize(scene, view, viewport, scroll, height, range);
}

GuildRailSceneResult guild_rail_scene_scroll(GuildRailScene* scene, const NavigationView* view,
                                             float delta_dips) noexcept {
    if (!ui_coordinate_valid(delta_dips)) return scene_error(scene, GuildRailSceneError::invalid_input);
    return guild_rail_scene_update(scene, view, scene->viewport, scene->scroll_dips + delta_dips);
}

const GuildRailRowWidget* guild_rail_scene_resolve(const GuildRailScene& scene,
                                                   UiWidgetHandle widget) noexcept {
    // materialize() adds the root and the spacer, then one widget per row: row n takes the slot 2 + n. Rows hold
    // handles of the current widgets only (every reset clears or rebuilds them).
    const u32 index = widget.slot - 2u;
    return index < scene.count && ui_widget_handle_equal(scene.rows[index].widget, widget) ? &scene.rows[index]
                                                                                           : nullptr;
}

const UiLayoutNode* guild_rail_scene_layout_node(const GuildRailScene& scene,
                                                 const GuildRailRowWidget& row) noexcept {
    return ui_widget_manager_layout_node(scene.widgets, row.widget);
}

GuildRailHit guild_rail_scene_hit_test(const GuildRailScene& scene, float x, float y) noexcept {
    const UiWidgetHandle widget = ui_widget_manager_hit_test(scene.widgets, x, y);
    const GuildRailRowWidget* row = guild_rail_scene_resolve(scene, widget);
    if (!row && ui_widget_handle_matches(scene.add_button, widget))
        return {0, widget, 0, false, false, true};
    return row ? hit_of(*row) : GuildRailHit{};
}

UiRect guild_rail_scene_add_rectangle(const GuildRailScene& scene) noexcept {
    const UiLayoutNode* node =
        scene.add_button.generation ? ui_widget_manager_layout_node(scene.widgets, scene.add_button) : nullptr;
    return node ? node->rectangle : UiRect{};
}

bool guild_rail_scene_focus_guild(GuildRailScene* scene, u64 guild_id) noexcept {
    if (guild_id == 0) {
        scene->focused_guild_id = 0;
        return ui_widget_manager_focus(&scene->widgets, ui_widget_invalid_handle());
    }
    for (u32 index = 0; index < scene->count; ++index) {
        const GuildRailRowWidget& row = scene->rows[index];
        if (row.view.id == guild_id && !row.view.unavailable &&
            ui_widget_manager_focus(&scene->widgets, row.widget)) {
            scene->focused_guild_id = guild_id;
            return true;
        }
    }
    return false;
}

bool guild_rail_scene_reveal_guild(GuildRailScene* scene, const NavigationView& view, u64 guild_id) noexcept {
    if (!scene->active || !guild_id) return false;
    for (u32 i = 0; i < view.guild_count; ++i) {
        if (view.guild_rows[i].id != guild_id) continue;
        if (view.guild_rows[i].unavailable) return false;
        // A guild inside a collapsed folder is represented by its header.
        u32 target = i;
        if (guild_view_row_hidden(view.guild_rows[i]))
            while (target && view.guild_rows[target].folder_role != GuildFolderRole::header)
                --target;
        const float top = row_top(*scene, view, target);
        const float height = guild_rail_scene_viewport_extent(*scene);
        float scroll = scene->scroll_dips;
        if (!ui_scroll_reveal_offset(top, top + row_extent(*scene), scroll, scroll + height, scroll,
                maximum(0.0f, content_height(*scene, &view) - height), &scroll)) return false;
        return guild_rail_scene_update(scene, &view, scene->viewport, scroll).ok() &&
            guild_rail_scene_focus_guild(scene, view.guild_rows[target].id);
    }
    return false;
}

GuildRailHit guild_rail_scene_page(GuildRailScene* scene, const NavigationView& view,
                                  bool reverse, bool from_home) noexcept {
    constexpr u32 kTops = 1024;
    // An active scene holds a clamped scroll and a viewport with an area.
    if (!scene->active || view.guild_count > kTops) return {};
    struct Source {
        const NavigationView* view;
        u64 tops[kTops], extents[kTops];
    };
    ScratchPages<Source> scratch;
    if (!scratch.data) return {};
    Source& source = *scratch.data;
    source.view = &view;
    float top = row_gap(*scene);
    for (u32 i = 0; i < view.guild_count; ++i) {
        const float reveal = reveal_of(*scene, view.guild_rows[i]);
        source.tops[i] = ui_extent_units(top);
        source.extents[i] = ui_extent_units(row_extent(*scene) * reveal);
        top += row_stride(*scene) * reveal;
    }
    u32 current = kUiListNoSelection;
    if (!from_home)
        for (u32 i = 0; i < view.guild_count; ++i)
            if (view.guild_rows[i].id == scene->focused_guild_id) { current = i; break; }
    const auto target = ui_list_page(view.guild_count, current, ui_extent_units(scene->scroll_dips),
        ui_extent_units(guild_rail_scene_viewport_extent(*scene)), ui_extent_units(content_height(*scene, &view)),
        reverse,
        [](void* context, u32 index) noexcept {
            const auto& s = *static_cast<Source*>(context);
            return UiListRowBounds{s.tops[index], s.tops[index] + s.extents[index]};
        }, [](void* context, u32 index) noexcept {
            const auto& s = *static_cast<Source*>(context);
            const auto& row = s.view->guild_rows[index];
            return row.id && !row.unavailable && s.extents[index] != 0;
        }, &source);
    if (!target.ok()) return {};
    const u64 id = view.guild_rows[target.index].id;
    if (!guild_rail_scene_update(scene, &view, scene->viewport, ui_extent_dips(target.scroll_units)).ok() ||
        !guild_rail_scene_focus_guild(scene, id)) return {};
    const auto* row = guild_rail_scene_resolve(*scene, scene->widgets.focused);
    return row ? hit_of(*row) : GuildRailHit{id, scene->widgets.focused, target.index, true, false};
}

#if !defined(MAICORD_TOUCH_SHELL)
void guild_rail_scene_set_horizontal(GuildRailScene* scene, bool horizontal) noexcept {
    if (scene->horizontal == horizontal) return;
    scene->horizontal = horizontal;
    clear_materialization(scene);
}
#endif

bool guild_rail_scene_folder_toggled(GuildRailScene* scene, u64 folder_id, bool expanded, u64 now_ms,
                                     bool animate) noexcept {
    if (!folder_id) return false;
    UiMotionTransition* slot = nullptr;
    for (auto& candidate : scene->folder_motion)
        if (candidate.scope.owner == folder_id) slot = &candidate;
    const float from = slot && slot->active ? slot->value : expanded ? 0.0f : 1.0f;
    if (!slot)
        for (auto& candidate : scene->folder_motion)
            if (!candidate.scope.owner || !candidate.active) {
                slot = &candidate;
                break;
            }
    if (!slot) return false;
    const UiMotionScope scope{folder_id, 1};
    if (slot->scope.owner != folder_id) ui_motion_transition_reset(slot, scope, from);
    // Ticking with an unchanged sample time starts the deadline at now_ms.
    ui_motion_transition_tick(slot, scope, expanded ? 1.0f : 0.0f, now_ms, kFolderMotion, !animate);
    if (!slot->active) slot->scope.owner = 0;
    scene->content_height = -1.0f; // force the next update to re-layout
    return true;
}

bool guild_rail_scene_tick(GuildRailScene* scene, u64 now_ms, bool animate) noexcept {
    bool changed = false;
    for (auto& slot : scene->folder_motion) {
        if (!slot.scope.owner) continue;
        changed = ui_motion_transition_tick(&slot, slot.scope, slot.target, now_ms, kFolderMotion, !animate) ||
                  changed;
        if (!slot.active) {
            slot.scope.owner = 0;
            changed = true;
        }
    }
    return changed;
}

u64 guild_rail_scene_next_wake(const GuildRailScene& scene) noexcept {
    u64 wake = 0;
    for (const auto& slot : scene.folder_motion) {
        const u64 deadline = slot.scope.owner ? ui_motion_transition_next_wake(slot, slot.scope, false) : 0;
        wake = earliest_deadline(wake, deadline);
    }
    return wake;
}

namespace {
bool guild_rail_indicator_parameter_tick(UiMotionTransition* motion, UiMotionScope scope, float target, u64 now_ms,
                                         bool animate) noexcept {
    if (motion->scope.owner != scope.owner || motion->scope.generation != scope.generation)
        ui_motion_transition_reset(motion, scope, target);
    return ui_motion_transition_tick(motion, scope, target, now_ms, {200, UiMotionCurve::css_ease_out}, !animate);
}
} // namespace

bool guild_rail_indicator_tick(GuildRailIndicator* pill, UiMotionScope scope,
                               bool selected, bool hovered, bool unread,
                               u64 now_ms, bool animate) noexcept {
    const float height = selected ? 1.f : hovered ? .375f : 0.f;
    const float visibility = selected || hovered || unread ? 1.f : 0.f;
    bool changed = guild_rail_indicator_parameter_tick(&pill->height, scope, height, now_ms, animate);
    return guild_rail_indicator_parameter_tick(&pill->visibility, scope, visibility, now_ms, animate) || changed;
}

u64 guild_rail_indicator_next_wake(const GuildRailIndicator& pill) noexcept {
    // A pill at rest has no deadline.
    if (!pill.height.active && !pill.visibility.active) return 0;
    return earliest_deadline(ui_motion_transition_next_wake(pill.height, pill.height.scope, false),
                             ui_motion_transition_next_wake(pill.visibility, pill.visibility.scope, false));
}

} // namespace maicord
