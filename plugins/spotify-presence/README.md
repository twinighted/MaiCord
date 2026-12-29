# Spotify Presence

A native MaiCord plugin for the stock build (the build with the plugin system).
It shows the track that plays on **your Spotify account** as a "Listening"
activity on your Discord profile. It does not read the Spotify desktop app, its
window title or SMTC. It asks Spotify's Web API what your account plays.

Plugin API: ABI 6, API level 2, two permissions: `act_presence`
("Set your activity") and the implied `network`, with hosts
`accounts.spotify.com` and `api.spotify.com`.

## Why this needs its own sign-in

Stock Discord and third-party clients such as Serein, Dorion and Yapfast show
"Listening to Spotify" with album art because Discord's servers hold the
account's Spotify connection and send the real Spotify payload (`sync_id`,
`party`, `assets.large_image = spotify:<art>`). The built-in Spotify code of
MaiCord (`src/app/account/spotify_activity.cpp`) was removed from this fork in
commit `8350ef7e1`, and the plugin API does not give a plugin the Discord
token, Discord hosts or those payload fields. A plugin therefore cannot make
the true Spotify card. This plugin uses your own Spotify developer app
(PKCE OAuth, no client secret, no secret in the repo) and the closest fields
the plugin API allows:

| Field    | Value                                              |
|----------|----------------------------------------------------|
| type     | Listening (`MC_ACTIVITY_LISTENING`, 2)             |
| name     | `Spotify`                                          |
| details  | track name (up to 128 bytes)                       |
| state    | artists joined with `, ` (up to 128 bytes)         |
| start/end| track start and end, from `progress_ms` and `duration_ms` |

Discord shows the small "Listening to Spotify" text with the track and artist,
the elapsed bar and the time left. It does not show album art, the album name,
the Spotify logo or a "Listen on Spotify" link; the API has no field for them.
A free Spotify account works. Ads and podcasts are not shown (only
`currently_playing_type = track` with `is_playing = true`).

## One-time setup (about 3 minutes)

1. Open <https://developer.spotify.com/dashboard> and log in with your Spotify
   account.
2. **Create app**. Any name and description. Under **Redirect URIs** add
   exactly `http://127.0.0.1:8888/callback` and save.
3. Open the app > **Settings > User Management** and add your own Spotify
   account (name and email of the account you listen with). A development-mode
   app only lets these accounts sign in. A free account is enough.
4. Copy the app's **Client ID**.
5. In MaiCord open **Settings > Plugins > Spotify Presence**, click the cog,
   turn on **Spotify Presence** and paste the Client ID.
6. Turn on **1. Start sign-in (opens your browser)**. Approve the access on
   Spotify's page. The browser then tries to open
   `http://127.0.0.1:8888/callback?code=...` and shows a "can't reach this
   page" error. That is expected; nothing listens on that port.
7. Copy the whole address from the browser's address bar and paste it into
   **2. Paste the link you were sent to** (press Enter or click outside the
   box). When it works, MaiCord shows "Signed in to Spotify." and the field
   clears.
8. Play a song on any Spotify client or the web player with that account.
   Your status appears within about 20 seconds.

The sign-in token is stored in the Secret setting **Spotify sign-in token**,
sealed at rest by MaiCord. To sign out, clear that field: the status is cleared
and all timers stop. The plugin never logs in to Discord and needs no Discord
password or token. Use MaiCord while signed in; if Discord is signed out the
status cannot be set and the plugin probes slowly until it can.

## Install

1. Use the stock maiCord build, not the optimized fork (the fork removed
   plugins).
2. Open **Settings > Advanced** and turn on **Developer Mode**.
3. Put `spotify-presence.dll` into `%LOCALAPPDATA%\MaiCord\plugins\dev\`
   (create the `dev` folder if it is missing).
4. Open **Settings > Plugins > Developer** (or wait a moment). MaiCord copies
   the DLL into `%LOCALAPPDATA%\MaiCord\plugins\` and shows the sideload
   consent. Accept it, including `act_presence` and the two network hosts.
5. Do the one-time setup above.

## How it stays cheap

- One one-shot timer (id 1), never a repeating timer. No timer exists while a
  request is in flight, while the plugin is off, or while no sign-in token is
  saved. In those states the plugin does no work and does not wake up: CPU is
  0% and RAM is the loaded DLL plus its small state.
- While a track plays: one tiny `currently-playing` GET every **20 seconds**,
  or at the end of the track plus 2 seconds if the track ends sooner (never
  less than 2 seconds).
- Nothing playing, paused, an ad, or Discord not ready: one GET every
  **60 seconds**. The API has no Spotify event and no sign-in event, so a slow
  probe is the only way to notice that playback started.
- Same track and timestamps still correct: the poll updates nothing and sends
  nothing to Discord. A seek of more than 2 seconds updates the status.
- Errors: back off 30 s, 60 s, ... up to 5 minutes. A 401 drops the access
  token and refreshes once right away; a rejected refresh token (400/401)
  clears the tokens, clears the status and stops all timers.
- Access token is refreshed only when it is missing or within 60 seconds of
  expiry; `expires_in` is taken from the token answer.
- The status is cleared when nothing plays, when the plugin is turned off,
  when the plugin stops or is disabled, when the sign-in token is cleared, and
  when the sign-in expires.
- Added RAM: the DLL is about 27 KB on disk; the plugin state is 112 bytes;
  settings and responses are a few KB. Expected idle CPU (plugin off or no
  sign-in): 0%. While playing: one small HTTPS request per 20 s, far below 0.1%.

Not allowed by the plugin API: the real Spotify activity payload (album art,
album name, `sync_id`, `party`, logo), a Spotify or sign-in event hook, an
account-ready hook, and response headers such as `Retry-After` (429 waits for
the normal backoff instead).

## Build

`build/spotify-presence.dll` is the prebuilt plugin (Windows x64). To rebuild,
use a stock MaiCord checkout (it has `include/maicord/sdk/` and
`tools/maicord-plugin/`), copy this folder into it, then run:

```
tools\maicord-plugin\maicord-plugin.cmd build --dir plugins\spotify-presence
```

`maicord-plugin build` compiles with the pinned clang and lld-link and checks
the DLL's PE headers and descriptor (no entry point, no imports, one export
`maicord_plugin_v6`). `maicord-plugin check` runs the same checks.

Files:

- `plugin.cpp` - the whole plugin: PKCE sign-in, token handling, track parser,
  activity publish, adaptive one-shot timer.
- `build/spotify-presence.dll` - built copy for Windows x64.
