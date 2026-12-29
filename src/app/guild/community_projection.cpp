#include "community_internal.hpp"
#include "control_rows.hpp"
#include "../chat/messages/history.hpp"
#include "maicord/model/chat/sorted_search.hpp"
#include "maicord/core/scratch_pages.hpp"

namespace maicord::app_detail {
namespace community_detail {

Owner* owner;
u64 lifetime_serial;

Background* background;

ChatStateStore& state() noexcept { return g_app.account_ui->chat_state; }
Slice<u32> json_scratch() noexcept { return {g_app.account_ui->message_history_page_structurals, 16384}; }
bool ensure_background() noexcept {
    if (!g_app.account_ui) return false;
    if (!background) {
        background = commit_pages<Background>();
        if (!background) return false;
        background->account_scope = application_account_scope();
    }
    if (background->account_scope != application_account_scope()) {
        const u64 request = background->request_id;
        SecureZeroMemory(background, sizeof(Background));
        background->account_scope = application_account_scope();
        application_cancel_request(account_module_guild_community, request);
    }
    return true;
}
bool enqueue(GuildCommunityOperation op, u64 guild_id) noexcept {
    if (!ensure_background() || !guild_id) return false;
    auto& b = *background;
    for (u32 i = 0; i < b.queue_count; ++i)
        if (b.queue[i].op == op && b.queue[i].guild_id == guild_id) return true;
    if (b.queue_count >= kQueueCapacity) return false;
    b.queue[b.queue_count++] = {guild_id, op};
    pump_message_history();
    return true;
}
const GuildRecord* guild(u64 id) noexcept {
    return g_app.account_ui ? chat_state_store_find_guild(state(), id) : nullptr;
}
bool self_member_known(const GuildRecord& g) noexcept {
    return (g.settings.known & guild_settings_self_member) != 0;
}
bool rules_gated(const GuildRecord& g) noexcept {
    return guild_rules_gate(g.upload_features, g.settings.self_member, self_member_known(g));
}

bool modal_submission(GuildCommunityOperation op) noexcept {
    return op == GuildCommunityOperation::verification_submit ||
           op == GuildCommunityOperation::onboarding_submit;
}
bool modal_request_current(const Request& request) noexcept {
    if (!owner || !owner->scene.active || owner->guild_id != request.guild_id ||
        (modal_submission(request.op) && owner->phase != Phase::submitting))
        return false;
    switch (request.op) {
    case GuildCommunityOperation::verification_get:
    case GuildCommunityOperation::verification_submit: return owner->mode == Mode::rules;
    case GuildCommunityOperation::onboarding_get:
    case GuildCommunityOperation::onboarding_submit: return owner->mode == Mode::onboarding;
    default: return false;
    }
}
void discard_modal_submissions() noexcept {
    if (!background) return;
    u32 kept = 0;
    for (u32 i = 0; i < background->queue_count; ++i)
        if (!modal_submission(background->queue[i].op)) background->queue[kept++] = background->queue[i];
    background->queue_count = kept;
}
void pop_request() noexcept {
    auto& b = *background;
    sorted_erase_gap(b.queue, b.queue_count, 0);
    --b.queue_count;
}

// These bounds describe what the modal can show, independently of the larger decoded models (whose counts the decoders
// cap at their arrays). Recompute before submission instead of trusting footer state.
bool rules_presentation_complete(const Owner& p) noexcept {
    if (p.form.truncated || !guild_verification_supported(p.form)) return false;
    u32 text_bytes = 0, controls = 0, editors = 0;
    bool agree = false;
    for (u32 f = 0; f < p.form.field_count; ++f) {
        const auto& field = p.form.fields[f];
        if (field.type == GuildVerificationFieldType::terms) {
            ++controls;
            if (field.value_count) ++controls;
            if (!agree) ++controls;
            agree = true;
            for (u32 v = 0; v < field.value_count; ++v)
                text_bytes += (v ? 1u : 0u) + decimal_digits(v + 1) + 2u + field.values[v].bytes;
        } else {
            ++controls;
            if (field.type == GuildVerificationFieldType::text_input ||
                field.type == GuildVerificationFieldType::paragraph)
                ++editors;
        }
    }
    return text_bytes <= sizeof(p.banks[0]) && controls <= kControlCapacity && editors <= kEditors;
}

}
namespace {

u32 onboarding_option_bytes(const GuildOnboarding& model, const GuildOnboardingPrompt& prompt) noexcept {
    u32 bytes = 0;
    for (u32 o = 0; o < prompt.option_count; ++o) {
        const auto& option = model.options[prompt.first_option + o];
        bytes += option.title.bytes;
        if (option.emoji.bytes && !option.emoji_id) bytes += option.emoji.bytes + 1u;
    }
    return bytes;
}

}
namespace community_detail {

bool onboarding_presentation_complete(const Owner& p) noexcept {
    const auto& model = p.onboarding;
    if (model.truncated) return false;
    const u32 flow_count = guild_onboarding_flow_prompts(model, {});
    u32 flow_step = 0;
    for (u32 i = 0; i < model.prompt_count; ++i) {
        const auto& prompt = model.prompts[i];
        if (!prompt.option_count || !prompt.in_onboarding) continue;
        // Reserve the largest footer used on this page, including the
        // submitting phase, so a queued write has the same admission rule.
        const u32 progress = utf8_literal("Question ").bytes + decimal_digits(++flow_step) +
                             utf8_literal(" of ").bytes + decimal_digits(flow_count);
        const u32 status = maximum(p.status.bytes, maximum(progress, utf8_literal("Finishing\xE2\x80\xA6").bytes));
        const u32 instructions =
            (prompt.single_select ? utf8_literal("Pick one") : utf8_literal("Pick as many as you like")).bytes +
            (prompt.required ? utf8_literal(" (required).") : utf8_literal(".")).bytes;
        if (onboarding_option_bytes(model, prompt) + instructions + status > sizeof(p.banks[0]) ||
            1u + prompt.option_count > kControlCapacity)
            return false;
    }
    return true;
}
bool modal_presentation_complete(const Owner& p) noexcept {
    if (p.mode == Mode::rules) return rules_presentation_complete(p);
    if (p.mode == Mode::onboarding) return onboarding_presentation_complete(p);
    return true;
}
bool onboarding_required_complete(const GuildOnboarding& model) noexcept {
    for (u32 i = 0; i < model.prompt_count; ++i)
        if (model.prompts[i].in_onboarding && model.prompts[i].required &&
            !guild_onboarding_prompt_answered(model, i))
            return false;
    return true;
}

}
namespace {

constexpr Utf8View kIncompleteForm =
    utf8_literal("These rules or questions can't be shown completely here. Open Discord to continue.");

}
namespace community_detail {

bool editable() noexcept {
    return owner && owner->scene.active && owner->phase != Phase::submitting && owner->phase != Phase::loading;
}

void bind_editor(u32 slot, u64 control, const Utf8View& text, u32 limit, bool multiline) noexcept {
    const u32 bytes = minimum<u32>(text.bytes, kEditorBytes);
    copy_bytes(owner->editor_text[slot], text.data, bytes);
    Editors::load(slot, bytes, limit, multiline);
    owner->editor_controls[slot] = control;
}
int editor_slot(u64 control) noexcept {
    for (u32 i = 0; owner && i < kEditors; ++i)
        if (owner->editor_controls[i] == control) return static_cast<int>(i);
    return -1;
}

}
namespace {

Utf8View editor_value(u64 control) noexcept {
    const int slot = editor_slot(control);
    return slot >= 0 ? message_composer_text(owner->models[slot]) : Utf8View{};
}

}
namespace community_detail {

bool rules_answers(GuildVerificationAnswer* answers) noexcept {
    const auto& p = *owner;
    for (u32 f = 0; f < p.form.field_count; ++f) {
        answers[f] = p.answers[f];
        const auto type = p.form.fields[f].type;
        if (type == GuildVerificationFieldType::text_input ||
            type == GuildVerificationFieldType::paragraph) {
            answers[f].text = editor_value(control_text_base + f);
            answers[f].answered = answers[f].text.bytes != 0;
        } else if (type == GuildVerificationFieldType::verification) {
            answers[f].agreed = true;
        }
    }
    return guild_verification_answers_complete(p.form, {answers, p.form.field_count});
}
void clear_editors() noexcept {
    for (u32 i = 0; i < kEditors; ++i) {
        owner->editor_controls[i] = 0;
        message_composer_refresh_borrowed(&owner->models[i], 0);
    }
}

}
namespace {

UiSettingsControl& add_control(u64 id, const Utf8View& label, const Utf8View& description, UiSettingsControlKind kind,
                               bool enabled = true, bool checked = false,
                               UiSettingsVariant variant = UiSettingsVariant::standard) noexcept {
    return control_row_add({owner->controls, owner->presentation, nullptr, &owner->control_count, kControlCapacity},
                           id, label, description, kind, enabled, checked, {variant, 0, kUiSettingsNoDefault});
}
void notice(u64 id, const Utf8View& label, const Utf8View& description, const Utf8View& action = {}) noexcept {
    add_control(id, label, description, UiSettingsControlKind::notice).action_label = action;
}
void set_footer(const Utf8View& status, const Utf8View& save, const Utf8View& reset, bool visible, bool can_save,
                bool saving, bool failed) noexcept {
    owner->footer = {status, save, reset, visible, can_save, saving, failed};
}
const UiSettingsEditor* editor_view(u64 control, Utf8View placeholder, bool enabled) noexcept {
    const int slot = editor_slot(control);
    return slot < 0 ? nullptr : Editors::view(slot, control, placeholder, enabled);
}

}
namespace community_detail {

Utf8View guild_name(u64 guild_id) noexcept {
    const auto* g = guild(guild_id);
    return g ? chat_state_store_guild_name(state(), *g) : Utf8View{};
}
Utf8View failure_text(const RestClientResponse& response, const Utf8View& fallback) noexcept {
    if (!response.transport_ok()) return utf8_literal("Couldn't reach Discord. Try again.");
    switch (guild_community_classify(response.status_code)) {
    case GuildCommunityOutcome::rate_limited: return utf8_literal("Slow down. Try again in a moment.");
    case GuildCommunityOutcome::forbidden: return utf8_literal("You are not allowed to do this.");
    case GuildCommunityOutcome::not_found: return utf8_literal("This is gone.");
    default: return fallback;
    }
}

}
namespace {

void project_rules(Bank& bank) noexcept {
    auto& p = *owner;
    const bool edit = editable();
    p.content.description = utf8_literal("Before you can talk here, read and agree to the rules.");
    if (p.phase == Phase::loading || p.phase == Phase::idle) {
        notice(control_notice, {}, utf8_literal("Loading the rules\xE2\x80\xA6"));
        set_footer({}, utf8_literal("Submit"), utf8_literal("Cancel"), true, false, true, false);
        return;
    }
    if (p.phase == Phase::failed && !p.form.field_count) {
        notice(control_notice, utf8_literal("Couldn't load the rules"), p.status, utf8_literal("Try again"));
        set_footer(p.status, utf8_literal("Submit"), utf8_literal("Cancel"), true, false, false, true);
        return;
    }
    if (!rules_presentation_complete(p)) {
        notice(control_notice, utf8_literal("This form can't be completed here"), kIncompleteForm);
        set_footer(kIncompleteForm, utf8_literal("Submit"), utf8_literal("Cancel"), true, false, false, true);
        return;
    }
    if (p.form.description.bytes)
        p.content.description = guild_verification_text(p.form, p.form.description);
    bool agree_shown = false;
    for (u32 f = 0; f < p.form.field_count; ++f) {
        const auto& field = p.form.fields[f];
        const Utf8View label = guild_verification_text(p.form, field.label);
        const Utf8View description = guild_verification_text(p.form, field.description);
        switch (field.type) {
        case GuildVerificationFieldType::terms:
            add_control(control_category + f, label.bytes ? label : utf8_literal("Agree to the server rules"), {},
                        UiSettingsControlKind::category);
            // One numbered list in a single box, as the official client shows the rules.
            if (field.value_count) {
                const u32 start = bank.used;
                for (u32 v = 0; v < field.value_count; ++v) {
                    if (v) bank.add("\n");
                    bank.number(v + 1);
                    bank.add(". ");
                    bank.add(guild_verification_text(p.form, field.values[v]));
                }
                notice(control_rule_base + f * kGuildVerificationValueMaximum, {}, bank.since(start));
            }
            if (!agree_shown)
                add_control(control_agree, utf8_literal("I agree to the rules"), {},
                            UiSettingsControlKind::toggle, edit, p.answers[f].agreed);
            agree_shown = true;
            break;
        case GuildVerificationFieldType::text_input:
        case GuildVerificationFieldType::paragraph: {
            const bool paragraph = field.type == GuildVerificationFieldType::paragraph;
            const u64 id = control_text_base + f;
            const auto* view = editor_view(id, guild_verification_text(p.form, field.placeholder), edit);
            if (view)
                add_control(id, label, description,
                            paragraph ? UiSettingsControlKind::multiline : UiSettingsControlKind::edit, edit)
                    .editor = view;
            break;
        }
        case GuildVerificationFieldType::multiple_choice: {
            add_control(control_choice_base + f, label, description, UiSettingsControlKind::radio, edit)
                .selected_choice = p.answers[f].answered ? p.answers[f].choice : kUiSettingsNoChoice;
            break;
        }
        case GuildVerificationFieldType::verification:
            notice(control_category + f, label.bytes ? label : utf8_literal("Verified account"),
                   description.bytes ? description
                                     : utf8_literal("Verification: passed."));
            break;
        default:
            notice(control_category + f, label.bytes ? label : utf8_literal("Unsupported question"),
                   utf8_literal("Answer this question in the Discord app or on the web."));
            break;
        }
    }
    GuildVerificationAnswer answers[kGuildVerificationFieldMaximum];
    const bool complete = rules_answers(answers);
    Utf8View status = p.status;
    if (!status.bytes && p.phase == Phase::submitting) status = utf8_literal("Submitting\xE2\x80\xA6");
    if (!status.bytes && !complete) status = utf8_literal("Agree to the rules to start talking.");
    set_footer(status, utf8_literal("Submit"), utf8_literal("Cancel"), true,
               complete && application_account_connected() && p.phase != Phase::submitting &&
                   p.phase != Phase::done,
               p.phase == Phase::submitting, p.failed);
}

// Multiple-choice labels live in the form bank; the radio borrows them.
Utf8View g_choice_views[kGuildVerificationFieldMaximum][kGuildVerificationValueMaximum];
void bind_choices() noexcept {
    auto& p = *owner;
    for (u32 i = 0; i < p.control_count; ++i) {
        auto& c = p.controls[i];
        if (c.id < control_choice_base || c.id >= control_choice_base + kGuildVerificationFieldMaximum)
            continue;
        const u32 f = static_cast<u32>(c.id - control_choice_base);
        const auto& field = p.form.fields[f];
        for (u32 v = 0; v < field.value_count; ++v)
            g_choice_views[f][v] = guild_verification_text(p.form, field.values[v]);
        c.choices = {g_choice_views[f], field.value_count};
    }
}

void option_row(Bank& bank, u32 option_index, bool enabled) noexcept {
    auto& p = *owner;
    const auto& option = p.onboarding.options[option_index];
    const u32 start = bank.used;
    if (option.emoji.bytes && !option.emoji_id) {
        bank.add(guild_onboarding_text(p.onboarding, option.emoji));
        bank.add(" ");
    }
    bank.add(guild_onboarding_text(p.onboarding, option.title));
    add_control(control_option_base + option_index, bank.since(start),
                guild_onboarding_text(p.onboarding, option.description), UiSettingsControlKind::toggle, enabled,
                option.selected);
}
void project_onboarding(Bank& bank) noexcept {
    auto& p = *owner;
    const bool edit = editable();
    if (p.phase == Phase::loading || p.phase == Phase::idle) {
        notice(control_notice, {}, utf8_literal("Loading\xE2\x80\xA6"));
        set_footer({}, utf8_literal("Next"), utf8_literal("Skip"), true, false, true, false);
        return;
    }
    if (p.phase == Phase::failed && !p.onboarding.prompt_count) {
        notice(control_notice, utf8_literal("Couldn't load this server's questions"), p.status,
               utf8_literal("Try again"));
        set_footer(p.status, utf8_literal("Next"), utf8_literal("Close"), true, false, false, true);
        return;
    }
    if (!onboarding_presentation_complete(p)) {
        notice(control_notice, utf8_literal("These questions can't be completed here"), kIncompleteForm);
        set_footer(kIncompleteForm, utf8_literal("Finish"), utf8_literal("Close"), true, false, false, true);
        return;
    }
    if (!p.flow_count) {
        notice(control_notice, utf8_literal("You're all set"), utf8_literal("This server has no questions for you."));
        set_footer({}, utf8_literal("Finish"), utf8_literal("Close"), true, application_account_connected(),
                   false, false);
        return;
    }
    const u32 step = minimum(p.step, p.flow_count - 1);
    const u32 index = p.flow[step];
    const auto& prompt = p.onboarding.prompts[index];
    p.content.description = guild_onboarding_text(p.onboarding, prompt.title);
    const u32 start = bank.used;
    bank.add(prompt.single_select ? utf8_literal("Pick one") : utf8_literal("Pick as many as you like"));
    bank.add(prompt.required ? utf8_literal(" (required).") : utf8_literal("."));
    add_control(control_category + index, guild_onboarding_text(p.onboarding, prompt.title), bank.since(start),
                UiSettingsControlKind::category);
    for (u32 o = 0; o < prompt.option_count; ++o) option_row(bank, prompt.first_option + o, edit);
    const bool last = step + 1 >= p.flow_count;
    const bool answered = !prompt.required || guild_onboarding_prompt_answered(p.onboarding, index);
    const u32 status_start = bank.used;
    if (p.status.bytes) bank.add(p.status);
    else if (p.phase == Phase::submitting) bank.add("Finishing\xE2\x80\xA6");
    else {
        bank.add("Question ");
        bank.number(step + 1);
        bank.add(" of ");
        bank.number(p.flow_count);
    }
    set_footer(bank.since(status_start), last ? utf8_literal("Finish") : utf8_literal("Next"),
               step ? utf8_literal("Back") : utf8_literal("Skip"), true,
               answered && p.phase != Phase::submitting && (!last || application_account_connected()),
               p.phase == Phase::submitting, p.failed);
}

}
namespace community_detail {

bool project() noexcept {
    if (!owner || !owner->scene.active) return true;
    auto& p = *owner;
    p.bank_index ^= 1;
    Bank bank{p.banks[p.bank_index], sizeof(p.banks[0]), 0};
    p.control_count = 0;
    reset_value(&p.content.description);
    switch (p.mode) {
    case Mode::rules: project_rules(bank); break;
    case Mode::onboarding: project_onboarding(bank); break;
    default: break;
    }
    if (p.mode == Mode::rules) bind_choices();
    p.content.controls = {p.controls, p.control_count};
    p.content.presentation = p.presentation;
    p.content.footer = &p.footer;
    ++p.content.revision;
    return settings_modal_update(p);
}
bool repaint() noexcept { return settings_modal_present(project()); }

}
}
