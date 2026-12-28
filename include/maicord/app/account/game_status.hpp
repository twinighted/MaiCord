#pragma once

#include "maicord/core/base.hpp"
#include "maicord/core/slice.hpp"

namespace maicord {

// Settings > Game status: the games a spoofed status can show, in the settings catalog's order. Each entry is the
// name friends see and Discord's application id for the game (its store listing). The picked game is published as the
// account's playing activity in place of a detected game while the switch is on.
inline constexpr u32 kGameStatusCount = 10;
struct GameStatusGame {
    Utf8View name;
    u64 application_id;
};
inline constexpr GameStatusGame kGameStatusGames[kGameStatusCount]{
    {utf8_literal("VALORANT"), 700136079562375258ull},
    {utf8_literal("Counter-Strike 2"), 1158877933042143272ull},
    {utf8_literal("ROBLOX"), 363445589247131668ull},
    {utf8_literal("Geometry Dash"), 356942674672091136ull},
    {utf8_literal("Minecraft"), 1402418491272986635ull},
    {utf8_literal("Fortnite"), 1402418703554842694ull},
    {utf8_literal("Apex Legends"), 542075586886107149ull},
    {utf8_literal("Grand Theft Auto V Legacy"), 1402418714716143646ull},
    {utf8_literal("Overwatch 2"), 356875221078245376ull},
    {utf8_literal("Asphalt Legends Unite"), 1124351901702570034ull},
};
// The game a stored pick shows; an out-of-range pick shows none.
constexpr GameStatusGame game_status_game(u32 pick) noexcept {
    return pick < kGameStatusCount ? kGameStatusGames[pick] : GameStatusGame{};
}
// Whether the spoofed status replaces the detected one: the switch is on and the pick names a game.
constexpr bool game_status_active(bool enabled, u32 pick) noexcept {
    return enabled && pick < kGameStatusCount;
}

} // namespace maicord
