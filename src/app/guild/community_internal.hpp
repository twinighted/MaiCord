#pragma once
// Shared by community.cpp and its parts (community_*.cpp); private to them.
#include "community.hpp"
#include "../settings/modal.hpp"
#include "maicord/core/text_bank.hpp"
#include "maicord/model/chat/bounded_edit.hpp"
#include "../account/account_access.hpp"
#include "../shell/content_page.hpp"

namespace maicord::app_detail {
namespace community_detail {}
using namespace community_detail;
namespace community_detail {

constexpr u64 kPageOwner = 0x4D4149434F4D4D55ull;
constexpr UiPageKey kPage{kPageOwner, 1};
constexpr u32 kControlCapacity = 96;
constexpr u32 kEditors = 4;
constexpr u32 kEditorBytes = 4000;
constexpr u32 kQueueCapacity = 8;

enum class Mode : u8 { none, rules, onboarding };
enum class Phase : u8 { idle, loading, ready, submitting, failed, done };
enum : u64 {
    control_notice = 1,
    control_agree,
    control_category,
    control_text_base = 100,   // + field index
    control_choice_base = 200, // + field index
    control_rule_base = 300,   // + field * 32 + value
    control_option_base = 1000,
};

struct Request {
    u64 guild_id;
    GuildCommunityOperation op;
};

struct Owner : SettingsDialog {
    UiSettingsControl controls[kControlCapacity];
    UiSettingsControlPresentation presentation[kControlCapacity];
    u32 control_count;
    UiSettingsEditor editors[kEditors];
    u64 editor_controls[kEditors];
    MessageComposer models[kEditors];
    BoundedEdit bindings[kEditors];
    char editor_text[kEditors][kEditorBytes];
    UiSettingsFooter footer;
    char title[160];
    Mode mode;
    Phase phase;
    bool failed;
    u64 lifetime, account_scope, profile_id;
    u64 guild_id;
    u16 guild_generation;
    Utf8View status;
    GuildVerificationForm form;
    GuildVerificationAnswer answers[kGuildVerificationFieldMaximum];
    char form_body[kGuildCommunityMaximumBodyBytes];
    u32 form_body_bytes;
    GuildOnboarding onboarding;
    u16 flow[kGuildOnboardingPromptMaximum];
    u32 flow_count, step;
    char banks[2][8192];
    u32 bank_index;
};

extern Owner* owner;
extern u64 lifetime_serial;

struct Background {
    u64 account_scope;
    Request queue[kQueueCapacity];
    u32 queue_count;
    Request flight;
    u64 request_id, retry_at;
    u64 modal_lifetime; // the modal a flight's response belongs to
    u64 gate_opened[16]; // servers whose rules opened on their own this session
    u32 gate_opened_count;
    u8 body[kGuildCommunityMaximumBodyBytes];
};

extern Background* background;
ChatStateStore& state() noexcept;
// The UI thread's transient JSON scratch (AccountUiRuntime::message_history_page_structurals): every decode here
// finishes before its caller returns.
Slice<u32> json_scratch() noexcept;
bool ensure_background() noexcept;
bool enqueue(GuildCommunityOperation op, u64 guild_id) noexcept;
const GuildRecord* guild(u64 id) noexcept;
bool self_member_known(const GuildRecord& g) noexcept;
bool rules_gated(const GuildRecord& g) noexcept;

using Bank = TextBank;

bool modal_submission(GuildCommunityOperation op) noexcept;
bool modal_request_current(const Request& request) noexcept;
void discard_modal_submissions() noexcept;
void pop_request() noexcept;
bool rules_presentation_complete(const Owner& p) noexcept;
bool onboarding_presentation_complete(const Owner& p) noexcept;
bool modal_presentation_complete(const Owner& p) noexcept;
bool onboarding_required_complete(const GuildOnboarding& model) noexcept;
bool editable() noexcept;
using Editors = SettingsEditors<&owner, editable>;
void bind_editor(u32 slot, u64 control, const Utf8View& text, u32 limit, bool multiline) noexcept;
int editor_slot(u64 control) noexcept;
bool rules_answers(GuildVerificationAnswer* answers) noexcept;
void clear_editors() noexcept;
Utf8View guild_name(u64 guild_id) noexcept;
Utf8View failure_text(const RestClientResponse& response, const Utf8View& fallback) noexcept;
bool project() noexcept;
bool repaint() noexcept;

}
}
