# Game Spoofer

A native MaiCord plugin for the stock build (the build with the plugin system).
It adds Settings > Plugins > **Game Spoofer** with an on/off switch and a list
of ten games. While it is on, your account publishes the picked game as its
Playing activity, so friends see the game and the elapsed timer. Turning it off,
disabling the plugin or closing MaiCord clears the activity.

Plugin API: ABI 6, API level 2, one permission: `act_presence`
("Set your activity and custom status"). No network hosts.

## Games

The ids were checked against Discord's detectable-games list
(`https://discord.com/api/v9/applications/detectable`) on 2026-12-29.

| Shown name                | Application id        | Discord's list name         |
|---------------------------|-----------------------|-----------------------------|
| VALORANT                  | 700136079562375258    | VALORANT                    |
| Counter-Strike 2          | 1158877933042143272   | Counter-Strike 2            |
| ROBLOX                    | 363445589247131668    | ROBLOX                      |
| Geometry Dash             | 356942674672091136    | Geometry Dash               |
| Minecraft                 | 1402418491272986635   | Minecraft                   |
| Fortnite                  | 1402418703554842694   | Fortnite                    |
| Apex Legends              | 542075586886107149    | Apex Legends                |
| Grand Theft Auto V Legacy | 1402418714716143646   | Grand Theft Auto V Legacy   |
| Overwatch 2               | 356875221078245376    | Overwatch                   |
| Asphalt Legends Unite     | 1124351901702570034   | Asphalt Legends Unite       |

Notes:

- The game ids are all real entries in Discord's list. `CS2` is listed as
  **Counter-Strike 2**, `ROBLOX` keeps that spelling, `GTA V (Legacy)` is
  **Grand Theft Auto V Legacy**, and `Asphalt 9` is **Asphalt Legends Unite**.
- The Overwatch id `356875221078245376` is listed by Discord as **Overwatch**,
  not "Overwatch 2". This plugin sends the name "Overwatch 2" with that id.
  Change the name in `plugin.cpp` if you want the list's spelling.
- Details and state are empty, like a game MaiCord detects itself. Discord
  shows the game name, its icon and the elapsed timer. The timer starts when
  you turn the spoofer on or change the game; there is no end timestamp.

## Install (stock MaiCord build)

1. Use the stock maiCord build, not the optimized fork (the fork removed
   plugins).
2. Open **Settings > Advanced** and turn on **Developer Mode**.
3. Put `game-spoofer.dll` into `%LOCALAPPDATA%\MaiCord\plugins\dev\` (create
   the `dev` folder if it is missing).
4. Open **Settings > Plugins > Developer** (or wait a moment). MaiCord copies
   the DLL into `%LOCALAPPDATA%\MaiCord\plugins\` and shows the sideload
   consent for the unreviewed plugin. Accept it, including the
   `act_presence` permission line.
5. Open the plugin's settings (the cog on its Settings > Plugins card), turn
   on **Game Spoofer**, and pick a game.

To turn it off, switch **Game Spoofer** off, or disable the plugin, or delete
it from Settings > Plugins. The activity is cleared in each case. Developer
Mode must stay on for a sideloaded plugin to run.

## Build

`build/game-spoofer.dll` is the prebuilt plugin. To rebuild it, use a stock
MaiCord checkout (it has `include/maicord/sdk/` and
`tools/maicord-plugin/`), copy this folder into it, then run:

```
tools\maicord-plugin\maicord-plugin.cmd build --dir plugins\game-spoofer
```

`maicord-plugin build` compiles with the pinned clang and lld-link and checks
the DLL's PE headers and descriptor (no entry point, no imports, one export
`maicord_plugin_v6`). `maicord-plugin dev --dir plugins\game-spoofer` copies
the new DLL straight into the dev folder for hot reload.

Files:

- `plugin.cpp` - the whole plugin.
- `build/game-spoofer.dll` - built copy for Windows x64.
