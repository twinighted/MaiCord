// Game Spoofer: shows the game you pick as your Discord game status.
//
// Built against the stock MaiCord plugin SDK (ABI 6, API level 2). The plugin
// sets a Playing activity with the picked game's Discord application id, so
// friends see the game, its icon and the elapsed time. Turning the switch off
// or unloading the plugin clears the activity.
#include <maicord/sdk/plugin.hpp>
using namespace mc;

MC_SETTINGS(
    (Toggle, enabled, "Game Spoofer", false,
     .description = "Show the picked game as your Discord game status."),
    (Choice, game, "Game", 0,
     .items = {"VALORANT", "Counter-Strike 2", "ROBLOX", "Geometry Dash", "Minecraft", "Fortnite",
               "Apex Legends", "Grand Theft Auto V Legacy", "Overwatch 2", "Asphalt Legends Unite"},
     .description = "The game your status shows while the spoofer is on.", .visible_if = Setting::enabled));

struct Game {
    Str name;
    u64 application_id;
};

// Verified against Discord's detectable-games list
// (https://discord.com/api/v9/applications/detectable) on 2026-12-29.
constexpr Game kGames[] = {
    {"VALORANT", 700136079562375258ull},
    {"Counter-Strike 2", 1158877933042143272ull},
    {"ROBLOX", 363445589247131668ull},
    {"Geometry Dash", 356942674672091136ull},
    {"Minecraft", 1402418491272986635ull},
    {"Fortnite", 1402418703554842694ull},
    {"Apex Legends", 542075586886107149ull},
    {"Grand Theft Auto V Legacy", 1402418714716143646ull},
    {"Overwatch 2", 356875221078245376ull},
    {"Asphalt Legends Unite", 1124351901702570034ull},
};
constexpr u32 kGameCount = sizeof(kGames) / sizeof(kGames[0]);
static_assert(kGameCount == 10);

struct State {
    u64 started_ms;  // when the shown game began; kept while the same pick stays on
    u32 pick;        // index in kGames of the activity the host holds
    u8 applied;      // the host accepted the activity
    u8 retry;        // the one-shot retry timer is armed
    u8 reserved[2];
};
MC_STATE(State, .version = 2);

static constexpr u64 kRetryTimerId = 1;
static constexpr u32 kRetryMs = 2000;

// Stops the one-shot retry timer when no retry is needed (activity accepted,
// spoofer switched off, or plugin stopping).
static void cancel_retry(Ctx& ctx) {
    State& state = ctx.state<State>();
    if (!state.retry) return;
    static_cast<void>(ctx.cancel_timer(kRetryTimerId));
    state.retry = 0;
}

// Arms one one-shot retry; the timer callback re-arms it only if apply fails again.
static void schedule_retry(Ctx& ctx) {
    State& state = ctx.state<State>();
    if (state.retry) return;
    if (ctx.timer(kRetryTimerId, kRetryMs, false) == MC_OK) state.retry = 1;
}

static void clear_activity(Ctx& ctx) {
    State& state = ctx.state<State>();
    cancel_retry(ctx);
    if (state.applied) ctx.set_activity(nullptr);
    state = {};
}

static void apply(Ctx& ctx) {
    State& state = ctx.state<State>();
    const bool enabled = ctx.settings().enabled;
    const u32 pick = ctx.settings().game;
    if (!enabled || pick >= kGameCount) {
        clear_activity(ctx);
        return;
    }
    // A new game, or the first time on, starts a new elapsed timer.
    if (!state.started_ms || state.pick != pick) {
        state.started_ms = ctx.now_ms();
        state.pick = pick;
        state.applied = 0;
    }
    Activity activity{};
    activity.type = MC_ACTIVITY_PLAYING;
    activity.application_id = kGames[pick].application_id;
    activity.name = kGames[pick].name;
    activity.start_ms = state.started_ms;
    if (ctx.set_activity(&activity) == MC_OK) {
        state.applied = 1;
        cancel_retry(ctx);
    } else {
        // The account may not be ready (signed out or still connecting): retry later.
        state.applied = 0;
        schedule_retry(ctx);
    }
}

// The toggle or the game changed: apply or clear right away.
static void on_setting(Ctx& ctx, const SettingChanged&) { apply(ctx); }

static void on_timer(Ctx& ctx, const Timer& timer) {
    if (timer.id != kRetryTimerId) return;
    State& state = ctx.state<State>();
    state.retry = 0;
    if (ctx.settings().enabled && !state.applied) apply(ctx);
}

static void start(Ctx& ctx) { apply(ctx); }

// The host also clears the plugin's activity when the plugin stops; doing it
// here keeps the state and the host in step.
static void stop(Ctx& ctx) {
    State& state = ctx.state<State>();
    cancel_retry(ctx);
    ctx.set_activity(nullptr);
    state = {};
}

MC_HOOKS(on_setting, on_timer);
MC_PLUGIN(.owner = 0x6D63'6773'7075'6666, .name = "Game Spoofer", .version = "1.0.0",
          .summary = "Shows a game you pick as your Discord game status.", .author = "Layzal Siyad",
          .permissions = MC_PERM_ACT_PRESENCE, .api_level = 2, .start = start, .stop = stop);
