#include "community_internal.hpp"
#include "card.hpp"
#include "../account/login/action_captcha.hpp"
#include "../account/account_presentation.hpp"
#include "channel_overview.hpp"
#include "../chat/composer/text_input.hpp"
#include "../shell/content_input.hpp"
#include "maicord/app/gateway/client_event.hpp"
#include "maicord/core/virtual_memory.hpp"
#include "maicord/core/log.hpp"

namespace maicord::app_detail {
namespace {

void activate(SettingsLayer*, const SettingsLayerActivation&) noexcept;
void choose(SettingsLayer*, u32) noexcept;
bool edited(SettingsLayer*, u64 control) noexcept {
    if (editor_slot(control) < 0) return false;
    owner->failed = false;
    reset_value(&owner->status);
    return true;
}
SettingsLayerEditor editor_hook(SettingsLayer*, u64 control) noexcept {
    const int slot = editor_slot(control);
    if (slot < 0) return {};
    return {&owner->models[slot], &owner->bindings[slot],
            control >= control_text_base && control < control_text_base + kGuildVerificationFieldMaximum &&
                owner->form.fields[control - control_text_base].type == GuildVerificationFieldType::paragraph};
}
constexpr SettingsLayerHooks kHooks{editor_hook, edited, activate, choose,
                                    [](SettingsLayer*) noexcept { application_guild_community_close(); },
                                    [](SettingsLayer*) noexcept { return repaint(); }, nullptr,
                                    [](SettingsLayer*) noexcept { return editable(); }};

bool ensure_owner() noexcept {
    if (owner) return true;
    owner = settings_modal_allocate<Owner>(kHooks);
    if (!owner) return false;
    for (u32 i = 0; i < kEditors; ++i)
        message_composer_initialize(&owner->models[i], {owner->editor_text[i], kEditorBytes});
    return true;
}
bool can_open() noexcept {
    return application_account_available() && g_app.renderer_ready && !g_app.text_form &&
           (!application_channel_overview_active() || application_guild_community_active()) && ensure_owner();
}
bool openable(u64 guild_id) noexcept { return guild(guild_id) && can_open(); }
void set_title(Utf8View title) noexcept {
    const u32 bytes = minimum<u32>(title.bytes, sizeof(owner->title));
    if (title.data != owner->title) copy_bytes(owner->title, title.data, bytes);
    owner->content.title = {owner->title, bytes};
}
bool switch_mode(Mode mode, u64 focus) noexcept {
    auto& p = *owner;
    application_composer_text_input_suspend();
    settings_layer_close_choice(&p.layer);
    p.mode = mode;
    p.failed = false;
    reset_value(&p.status);
    p.scene.focus = {UiSettingsTargetKind::control, kPage, focus};
    if (!repaint()) return false;
    if (focus) settings_layer_focus(&p.layer, {UiSettingsTargetKind::control, kPage, focus});
    return true;
}
bool open_modal(Mode mode, u64 guild_id, Utf8View title, u64 focus) noexcept {
    if (application_guild_community_active()) {
        const auto* g = guild(guild_id);
        if (!g) return false;
        discard_modal_submissions();
        owner->lifetime = ++lifetime_serial;
        owner->guild_id = guild_id;
        owner->guild_generation = g->generation;
        set_title(title);
        return switch_mode(mode, focus);
    }
    settings_modal_yield();
    auto& p = *owner;
    const auto* g = guild(guild_id);
    if (!g) return false;
    p.lifetime = ++lifetime_serial;
    p.mode = mode;
    p.account_scope = application_account_scope();
    p.profile_id = g_app.account.status.profile_id;
    p.guild_id = guild_id;
    p.guild_generation = g->generation;
    p.failed = false;
    reset_value(&p.status);
    clear_editors();
    set_title(title);
    if (!settings_dialog_begin(p, kPage, p.content.title)) return false;
    if (settings_dialog_show(p, kPage, focus, true, project) && repaint()) return true;
    application_guild_community_close(false);
    return false;
}
bool scope_current() noexcept {
    if (!owner || !application_account_available() || owner->account_scope != application_account_scope() ||
        owner->profile_id != g_app.account.status.profile_id)
        return false;
    const auto* g = guild(owner->guild_id);
    return g && g->generation == owner->guild_generation && !g->unavailable;
}

void reload() noexcept {
    auto& p = *owner;
    p.phase = Phase::loading;
    p.failed = false;
    reset_value(&p.status);
    if (p.mode == Mode::rules) enqueue(GuildCommunityOperation::verification_get, p.guild_id);
    else if (p.mode == Mode::onboarding) enqueue(GuildCommunityOperation::onboarding_get, p.guild_id);
}
bool submit_request(GuildCommunityOperation op) noexcept {
    auto& p = *owner;
    const Phase previous = p.phase;
    p.phase = Phase::submitting;
    if (enqueue(op, p.guild_id)) return true;
    p.phase = previous;
    p.status = utf8_literal("This couldn't be queued. Try again.");
    p.failed = true;
    return false;
}
void submit_modal() noexcept {
    auto& p = *owner;
    if (!p.footer.can_save || p.phase == Phase::submitting) return;
    if (!p.scene.active || !modal_presentation_complete(p) ||
        ((p.mode == Mode::rules || p.mode == Mode::onboarding) &&
         p.phase != Phase::ready && p.phase != Phase::failed))
        return;
    switch (p.mode) {
    case Mode::rules: {
        GuildVerificationAnswer answers[kGuildVerificationFieldMaximum];
        if (!rules_answers(answers)) return;
        for (u32 f = 0; f < p.form.field_count; ++f) {
            const auto type = p.form.fields[f].type;
            if (type == GuildVerificationFieldType::verification) p.answers[f].agreed = true;
        }
        if (!submit_request(GuildCommunityOperation::verification_submit)) return;
        break;
    }
    case Mode::onboarding:
        if (p.flow_count && (p.step >= p.flow_count || p.flow[p.step] >= p.onboarding.prompt_count ||
                             (p.onboarding.prompts[p.flow[p.step]].required &&
                              !guild_onboarding_prompt_answered(p.onboarding, p.flow[p.step]))))
            return;
        if (p.flow_count && p.step + 1 < p.flow_count) {
            ++p.step;
            p.scene.focus = {UiSettingsTargetKind::control, kPage, 0};
            break;
        }
        if (!onboarding_required_complete(p.onboarding)) return;
        if (!submit_request(GuildCommunityOperation::onboarding_submit)) return;
        break;
    default: break;
    }
    reset_value(&p.status);
    p.failed = false;
}
void reset_modal() noexcept {
    auto& p = *owner;
    if (p.mode == Mode::onboarding && p.step && p.phase != Phase::submitting) {
        --p.step;
        repaint();
        return;
    }
    application_guild_community_close();
}
void activate(SettingsLayer*, const SettingsLayerActivation& activation) noexcept {
    auto& p = *owner;
    const auto target = activation.value.target;
    switch (target.kind) {
    case UiSettingsTargetKind::close: application_guild_community_close(); return;
    case UiSettingsTargetKind::reset: reset_modal(); return;
    case UiSettingsTargetKind::save:
        submit_modal();
        if (owner) repaint();
        return;
    case UiSettingsTargetKind::control: break;
    default: return;
    }
    const u64 id = target.control_id;
    if (editor_slot(id) >= 0) {
        settings_layer_focus(&p.layer, target);
        return;
    }
    if (id == control_notice) {
        if (p.phase == Phase::failed) {
            reload();
            repaint();
        }
        return;
    }
    if (!editable() || !modal_presentation_complete(p)) return;
    if (id == control_agree) {
        for (u32 f = 0; f < p.form.field_count; ++f)
            if (p.form.fields[f].type == GuildVerificationFieldType::terms)
                p.answers[f].agreed = activation.value.checked;
        ui_settings_scene_animate_toggle(&p.scene, target, activation.value.checked, clock_monotonic_milliseconds());
    } else if (id >= control_choice_base && id < control_choice_base + kGuildVerificationFieldMaximum) {
        const u32 f = static_cast<u32>(id - control_choice_base);
        if (activation.value.selected_choice < p.form.fields[f].value_count) {
            p.answers[f].choice = activation.value.selected_choice;
            p.answers[f].answered = true;
        }
    } else if (id >= control_option_base && id < control_option_base + kGuildOnboardingOptionMaximum) {
        const u32 option = static_cast<u32>(id - control_option_base);
        for (u32 i = 0; i < p.onboarding.prompt_count; ++i) {
            const auto& prompt = p.onboarding.prompts[i];
            const u32 first = prompt.first_option;
            if (option < first || option >= first + prompt.option_count) continue;
            guild_onboarding_toggle(&p.onboarding, i, option - first);
            break;
        }
    }
    p.failed = false;
    reset_value(&p.status);
    repaint();
}
void choose(SettingsLayer*, u32) noexcept {}

// Body for a modal submit, built from the modal's current state.
u32 build_body(const Request& request) noexcept {
    auto& b = *background;
    if (!owner || owner->guild_id != request.guild_id) return 0;
    auto& p = *owner;
    if (modal_submission(request.op) && !modal_request_current(request)) return 0;
    switch (request.op) {
    case GuildCommunityOperation::verification_submit: {
        if (!rules_presentation_complete(p)) return 0;
        GuildVerificationAnswer answers[kGuildVerificationFieldMaximum];
        if (!rules_answers(answers)) return 0;
        return guild_verification_write_submit({p.form_body, p.form_body_bytes},
                                               {answers, p.form.field_count}, json_scratch(),
                                               {b.body, sizeof(b.body)});
    }
    case GuildCommunityOperation::onboarding_submit:
        if (!onboarding_presentation_complete(p) || !onboarding_required_complete(p.onboarding)) return 0;
        return guild_onboarding_write_responses(p.onboarding, clock_unix_milliseconds(),
                                                {b.body, sizeof(b.body)});
    default: return 0;
    }
}
void request_failed(const Request& request, Utf8View text) noexcept {
    if (owner && owner->scene.active && owner->guild_id == request.guild_id) {
        if (owner->phase == Phase::submitting || owner->phase == Phase::loading)
            owner->phase = Phase::failed;
        owner->failed = true;
        owner->status = text;
        repaint();
    }
    application_request_frame();
}

}

void application_guild_community_gateway(const GatewayClientEvent&, ConstSlice<u8>) noexcept {}


namespace {

const GuildRecord* composer_guild() noexcept {
    if (!g_app.account_ui) return nullptr;
    const auto& s = state();
    return s.home_selected ? nullptr : guild(s.selected_guild_id);
}
// A server previewed (lurked) from another client holds the composer too.
bool previewing(const GuildRecord& g) noexcept {
    return self_member_known(g) && (g.settings.self_member & guild_self_member_lurking);
}

}

// The selected server holds the composer until its rules are accepted.
static bool application_guild_community_composer_gated() noexcept {
    const auto* g = composer_guild();
    return g && (rules_gated(*g) || previewing(*g));
}

Utf8View application_guild_community_composer_notice() noexcept {
    const auto* g = composer_guild();
    if (g && previewing(*g))
        return utf8_literal("You are looking at this server without joining. Join it to send messages.");
    return g && rules_gated(*g) ? utf8_literal("Complete the server\xE2\x80\x99s rules to start talking")
                                : Utf8View{};
}

bool application_guild_community_composer_press() noexcept {
    const auto* g = composer_guild();
    if (!g || !rules_gated(*g)) return false;
    application_guild_community_open_rules(state().selected_guild_id);
    return true;
}

void application_guild_community_joined(u64 guild_id) noexcept {
    const auto* g = guild(guild_id);
    if (!g) return;
    const bool known = self_member_known(*g);
    if ((g->upload_features & guild_record_onboarding) &&
        (!known || !(g->settings.self_member & guild_self_member_onboarding_completed)) &&
        application_guild_community_open_onboarding(guild_id))
        return;
    if (rules_gated(*g)) application_guild_community_open_rules(guild_id);
}

bool application_guild_community_open_rules(u64 guild_id) noexcept {
    if (!openable(guild_id)) return false;
    reset_value(&owner->form);
    owner->form_body_bytes = 0;
    owner->phase = Phase::loading;
    reset_value(&owner->status);
    for (auto& answer : owner->answers) reset_value(&answer);
    char title[160];
    Bank bank{title, sizeof(title), 0};
    bank.add(guild_name(guild_id));
    if (!open_modal(Mode::rules, guild_id, bank.since(0), 0)) return false;
    reload();
    return repaint();
}

bool application_guild_community_open_onboarding(u64 guild_id) noexcept {
    if (!openable(guild_id)) return false;
    reset_value(&owner->onboarding);
    owner->flow_count = owner->step = 0;
    owner->phase = Phase::loading;
    reset_value(&owner->status);
    if (!open_modal(Mode::onboarding, guild_id, utf8_literal("Customize your experience"), 0)) return false;
    reload();
    return repaint();
}

void application_guild_community_frame() noexcept {
    if (!g_app.account_ui) return;
    // A gated server opens its rules on its own once per session.
    const auto& s = state();
    const u64 selected = s.home_selected ? 0 : s.selected_guild_id;
    if (selected && application_guild_community_composer_gated() && !g_app.text_form &&
        !application_channel_overview_active() && g_app.renderer_ready && ensure_background()) {
        auto& b = *background;
        bool opened = false;
        for (u32 i = 0; i < b.gate_opened_count && !opened; ++i) opened = b.gate_opened[i] == selected;
        if (!opened && b.gate_opened_count < 16) {
            b.gate_opened[b.gate_opened_count++] = selected;
            application_guild_community_open_rules(selected);
        }
    }
}

bool application_guild_community_active() noexcept { return owner && owner->scene.active; }

void application_guild_community_close(bool restore_focus) noexcept {
    if (!owner || !owner->scene.active) return;
    settings_modal_suspend(*owner);
    // A queued modal submit is dropped; one in flight finishes and is discarded.
    discard_modal_submissions();
    owner->mode = Mode::none;
    owner->lifetime = ++lifetime_serial;
    settings_modal_leave(*owner, restore_focus && application_account_available());
}

void application_guild_community_release() noexcept {
    application_guild_community_close(false);
    if (background) {
        application_cancel_request(account_module_guild_community, background->request_id);
        pages_release(background);
        background = nullptr;
    }
    if (!owner) return;
    for (auto& model : owner->models) message_composer_release(&model);
    settings_modal_free(owner);
}

bool application_guild_community_synchronize() noexcept {
    if (!owner || !owner->scene.active) return true;
    auto& p = *owner;
    if (!scope_current()) {
        application_guild_community_close(false);
        return true;
    }
    // The member's pending flag clears through GUILD_MEMBER_UPDATE.
    if (p.mode == Mode::rules && p.phase == Phase::done && !application_guild_community_composer_gated()) {
        application_guild_community_close();
        return true;
    }
    return settings_modal_refresh(p);
}

SettingsLayer* application_guild_community_settings_layer() noexcept {
    return owner ? &owner->layer : nullptr;
}

u64 application_guild_community_next_wake() noexcept {
    if (!background || background->request_id || !background->queue_count) return 0;
    return background->retry_at ? background->retry_at : 1;
}

bool application_guild_community_submit(u64 now) noexcept {
    application_guild_card_join_poll(now);
    // ensure_background also fails without the account's UI state.
    if (!background || !ensure_background() || background->request_id || !background->queue_count ||
        g_app.details_request_owner != MessageHistoryRequestOwner::none || !g_app.account.instance ||
        (background->retry_at && background->retry_at > now))
        return false;
    auto& b = *background;
    const Request request = b.queue[0];
    GuildCommunityRequest wire{};
    wire.guild_id = request.guild_id;
    wire.operation = request.op;
    if (guild_community_operation_has_body(request.op)) {
        const u32 bytes = build_body(request);
        if (!bytes) {
            pop_request();
            request_failed(request, utf8_literal("This couldn't be sent. Try again."));
            return false;
        }
        wire.body = b.body;
        wire.body_bytes = bytes;
    }
    const u64 id = application_next_request_id();
    // A join after a solved CAPTCHA carries its token (one armed retry).
    if (request.op == GuildCommunityOperation::guild_join &&
        application_guild_card_join_take_captcha(request.guild_id) &&
        !application_action_captcha_arm(ApplicationActionCaptchaKind::guild_join, request.guild_id, id, true))
        log_write(LogLevel::warning, "community", "join_captcha_arm_failed");
    const auto submitted = account_module_guild_community(g_app.account.instance, &wire, id);
    if (submit_busy(submitted, b.retry_at, now, 50)) return false;
    pop_request();
    b.retry_at = 0;
    if (!submitted.ok()) {
        log_u64(LogLevel::warning, "community", "submit_error", static_cast<u64>(submitted.error));
        request_failed(request, utf8_literal("This couldn't be sent. Try again."));
        return false;
    }
    b.flight = request;
    b.request_id = id;
    b.modal_lifetime = owner ? owner->lifetime : 0;
    g_app.details_request_owner = MessageHistoryRequestOwner::channel_overview;
    g_app.details_request_id = id;
    if (owner && owner->scene.active) repaint();
    return true;
}

bool application_guild_community_profile(u64 guild_id) noexcept {
    return application_account_available() && enqueue(GuildCommunityOperation::guild_profile_get, guild_id);
}

bool application_guild_community_join(u64 guild_id) noexcept {
    return application_account_available() && enqueue(GuildCommunityOperation::guild_join, guild_id);
}

bool application_guild_community_owns_response(u64 request_id) noexcept {
    return request_id && background && background->request_id == request_id;
}

bool application_guild_community_response(const RestClientResponse& response, Utf8View body) noexcept {
    if (!application_guild_community_owns_response(response.request_id)) return false;
    auto& b = *background;
    const Request request = b.flight;
    const bool same_modal = owner && owner->scene.active && owner->lifetime == b.modal_lifetime &&
                            owner->guild_id == request.guild_id;
    b.request_id = 0;
    if ((modal_submission(request.op) || request.op == GuildCommunityOperation::verification_get) &&
        (!same_modal || !modal_request_current(request)))
        return true;
    const bool ok = response.transport_ok() &&
                    guild_community_classify(response.status_code) == GuildCommunityOutcome::ok;
    if (response.transport_ok() && response.status_code == 429 && response.rate_limited &&
        response.retry_at_ms && !api_rejection_requires_action(response.rejection)) {
        if (b.queue_count < kQueueCapacity) {
            for (u32 i = b.queue_count; i > 0; --i) b.queue[i] = b.queue[i - 1];
            b.queue[0] = request;
            ++b.queue_count;
            b.retry_at = response.retry_at_ms;
            return true;
        }
    }
    // The server tag popout reads every answer itself (50001: private).
    if (request.op == GuildCommunityOperation::guild_profile_get || request.op == GuildCommunityOperation::guild_join) {
        application_guild_card_response(request.guild_id, request.op == GuildCommunityOperation::guild_join, response,
                                        body);
        return true;
    }
    if (!ok) {
        log_u64(LogLevel::warning, "community", "response_status", response.status_code);
        if (request.op == GuildCommunityOperation::verification_submit)
            request_failed(request, failure_text(response, response.status_code == 403
                                                               ? utf8_literal("You are not allowed to join this server.")
                                                               : utf8_literal("Your answers couldn't be submitted. Try again.")));
        else request_failed(request, failure_text(response, utf8_literal("That did not work. Try again.")));
        return true;
    }
    switch (request.op) {
    case GuildCommunityOperation::verification_get:
        if (!same_modal || owner->mode != Mode::rules) break;
        if (body.bytes <= sizeof(owner->form_body) &&
            guild_verification_decode(body, json_scratch(), &owner->form)) {
            copy_bytes(owner->form_body, body.data, body.bytes);
            owner->form_body_bytes = body.bytes;
            owner->phase = Phase::ready;
            u32 slot = 0;
            for (u32 f = 0; f < owner->form.field_count && slot < kEditors; ++f) {
                const auto type = owner->form.fields[f].type;
                if (type == GuildVerificationFieldType::text_input || type == GuildVerificationFieldType::paragraph)
                    bind_editor(slot++, control_text_base + f, {}, type == GuildVerificationFieldType::paragraph ? 1000 : 150,
                                type == GuildVerificationFieldType::paragraph);
            }
            if (!guild_verification_supported(owner->form))
                owner->status = utf8_literal("Some questions can only be answered in the Discord app.");
        } else {
            owner->phase = Phase::failed;
            owner->status = utf8_literal("The rules couldn't be read.");
        }
        repaint();
        break;
    case GuildCommunityOperation::verification_submit: {
        const auto status = guild_verification_decode_status(body, json_scratch());
        if (same_modal && owner->mode == Mode::rules) {
            owner->phase = Phase::done;
            owner->status = status == GuildApplicationStatus::submitted
                                ? utf8_literal("The server will review your application.")
                                : utf8_literal("Done.");
            repaint();
            if (status != GuildApplicationStatus::submitted && !application_guild_community_composer_gated())
                application_guild_community_close();
        }
        break;
    }
    case GuildCommunityOperation::onboarding_get:
        if (!same_modal || owner->mode != Mode::onboarding) break;
        if (guild_onboarding_decode(body, json_scratch(), &owner->onboarding)) {
            owner->flow_count = guild_onboarding_flow_prompts(owner->onboarding, {owner->flow, kGuildOnboardingPromptMaximum});
            owner->flow_count = minimum(owner->flow_count, kGuildOnboardingPromptMaximum);
            owner->step = 0;
            owner->phase = Phase::ready;
            if (!owner->onboarding.truncated &&
                (!owner->onboarding.enabled || !owner->flow_count)) {
                const u64 guild_id = owner->guild_id;
                application_guild_community_close();
                const auto* g = guild(guild_id);
                if (g && rules_gated(*g)) application_guild_community_open_rules(guild_id);
                break;
            }
        } else {
            owner->phase = Phase::failed;
            owner->status = utf8_literal("The questions couldn't be read.");
        }
        repaint();
        break;
    case GuildCommunityOperation::onboarding_submit:
        if (same_modal) {
            const u64 guild_id = owner->guild_id;
            u64 channel = 0;
            for (u32 i = 0; !channel && i < owner->onboarding.default_channel_count; ++i)
                if (const auto* c = chat_state_store_find_channel(state(), owner->onboarding.default_channels[i]))
                    if (c->guild_id == guild_id && chat_state_store_channel_visible(state(), *c))
                        channel = c->id;
            application_guild_community_close();
            if (channel) application_navigate_known_message(channel, 0);
            const auto* g = guild(guild_id);
            if (g && rules_gated(*g)) application_guild_community_open_rules(guild_id);
        }
        break;
    default: break;
    }
    return true;
}

u64 application_guild_community_caret_wake() noexcept {
    if (!application_guild_community_active()) return 0;
    return settings_layer_next_wake(owner->layer);
}

}
