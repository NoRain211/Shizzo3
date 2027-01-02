# Runtime options

Environment variables and command-line flags read by
`recomp_program_runner`. An unset variable means off unless the table says
otherwise. Diagnostics print to stderr.

## Player settings

`Launcher.exe` and `DOA3.exe` set all but `RECOMP_D3D_FOG`, then start the game. On macOS and Linux,
`launcher.sh` saves them to `private/launcher.json` and `run_game.sh` applies
them.

| Variable | Effect |
|---|---|
| `RECOMP_D3D_SCALE` | Render height multiplier, clamped to 1-8. 3 renders 1440 lines natively. The launcher sets height / 480. On Direct3D 11, above 1, a borderless window covers the primary screen and the game keeps its shape inside it, with black bars on a screen of another shape. SDL_GPU opens a resizable window of the scaled size, fullscreen in Steam Big Picture and on Steam Deck. |
| `RECOMP_D3D_MSAA` | MSAA sample count, clamped to 1-32. The GPU must support the count. |
| `RECOMP_D3D_SMAA` | Any value except `0` enables SMAA. Direct3D 11 only. |
| `RECOMP_D3D_WIDESCREEN` | Any value except `0` reports the dashboard's 16:9 setting to the game and shows it at 16:9. The 3D view widens; the HUD and menus keep their 4:3 shape in the center. `16:10`, `64:27` (2560x1080) or another `W:H` from 4:3 to 4:1 renders that shape instead. Online sessions and replays always render 16:9 and fit it to the window. |
| `RECOMP_D3D_HUD_STRETCH` | Any value except `0` leaves the HUD, menus and subtitles as the game draws them at 16:9 on the Xbox: they fill the picture's width instead of keeping 4:3 in the center, and so do the runner's own overlays. Off by default (the launcher's HUD row, `stretch_hud`). Other widescreen shapes are filled the same way, so 64:27 stretches the 2D layer by 16/9. Movies keep the film's shape. No effect at 4:3. It changes only this side's picture, online too. |
| `RECOMP_D3D_DISPLAY_MODE` | The launcher's Display Mode: `windowed`, `borderless` or `fullscreen` (exclusive at the monitor's mode). Unset keeps each platform's own rule: on Windows, a scaled picture fills the primary screen and a 480-line one opens in a window; on non-Steam Linux and macOS, scaled pictures stay windowed; Steam Big Picture and Steam Deck open fullscreen. F11 and Alt+Enter toggle a window with the chosen fullscreen kind without changing the setting. |
| `RECOMP_D3D_FPS` | Presenter-side semantic frame interpolation: `60` (default, off), `120` (2x), `180` (3x) or `240` (4x). Game simulation, input, audio and netplay stay locked to 60 Hz; intermediate sub-frames interpolate camera, object transforms, skinning, vertex animations, water and 2D UI. Live-switchable from PC Settings > Display > Frame Rate. |
| `RECOMP_D3D_VRR=1` | For G-SYNC and FreeSync variable-refresh displays on both Direct3D 11 and SDL_GPU (Vulkan and Metal): paces each presented frame on the `RECOMP_D3D_FPS` grid. When that target reaches the refresh rate the display reports, it drops back to tear-free presentation; if the rate is unknown, VRR pacing stays on. |
| `RECOMP_FREE_CAMERA` | `1` lets F1, `` ` `` or the right stick's click take the camera and fly it ([Free camera](free-camera.md)); its other options are listed there. |
| `RECOMP_KEYBOARD_PORT` | Player port the keyboard controls, `0`-`3` (`0`=P1 .. `3`=P4, default `0`). Allows playing on keyboard as P2-P4 alongside a controller on P1. |
| `RECOMP_KEYBOARD_SETTINGS` | Path to a JSON file of keyboard button bindings (e.g. `private/keyboard.json`). |
| `RECOMP_SOCD` | SOCD cleaning mode for opposite directions on a port: `neutral` (default), `up` (Up Priority), `last` (Last Input), or `off`. Runs on the host only (`socd` in `private/launcher.json`). |
| `RECOMP_STICK_DEADZONE` | Radial deadzone percentage for both analog sticks (`0`, `10`, `15`, `20`, `25`, `30`; default `0` = off). Rescales smoothly past the edge (`stickDeadzone` in `private/launcher.json`). |
| `RECOMP_TITLE_CATEGORIES` | `1` condenses the main menu: Time Attack, Survival, Tag Battle, Team Battle and Sparring share one carousel slot, and Watch with mode 0xe another. The slot shows the selected mode's own label and picture; the d-pad's Up and Down pick another and the confirm launches it. Off by default, the menu is the game's. Not on Europe 3.2 (no Quit Game entry there either; see [DOA3 Europe](doa3-eur-test.md)). |
| `RECOMP_KO_REPLAY` | `1` (or `dynamic`) replays the KO hit from three of the game's special-move cameras about 16 frames after it lands, the last shot at 85% speed, then plays the fall live and skips the game's own replay. Off by default. A stage KO (fence, hazard, fall) gets no replay, and fast game speed keeps the game's own. Never in netplay sessions, their replays, input logs or SyncTest; not on Europe 3.2 (unverified addresses). |
| `RECOMP_COMBO_DAMAGE` | `0` hides the combo's damage, which the host draws under the game's hit counter outside Sparring (launcher.json `comboDamage`, on by default). |
| `RECOMP_CRITICAL_STUN` | `0` leaves out the darker segment that shows a critical stun's allowance on the life bar, USA 3.0 only; Japan 3.1 and Europe 3.2 draw their own (`criticalStun`, on by default). Off online. |
| `RECOMP_LIFE_BAR_COLOUR` | Recolours the life bars: `default`, `red`, `orange`, `gold`, `yellow`, `lime`, `green`, `teal`, `cyan`, `sky`, `blue`, `indigo`, `purple`, `magenta`, `pink`, `white`, `silver` or `custom` (`lifeBarColour`). A reddish colour turns the damage trail's far end gold. Off online. |
| `RECOMP_LIFE_BAR_CUSTOM` | The `custom` colour as `RRGGBB`, white when missing (`lifeBarCustom`, set in `private/launcher.json`). |
| `RECOMP_FRAME_DATA` | Any value except `0` shows each side's last move in Sparring: its startup, active and recovery frames and its frame advantage on hit or guard ([HUD text](doa3-hud-text.md#sparrings-training-readouts)). USA 3.0 only. Off online. |
| `RECOMP_FRAME_METER` | Any value except `0` shows Sparring's frame meter: a block a frame for each side and the exchange's startup, total and advantage. USA 3.0 only. Off online. |
| `RECOMP_HOLD_FEEDBACK` | Any value except `0` says, after P1 holds in Sparring, whether the hold caught and which hold an attack needed. USA 3.0 only. Off online. |
| `RECOMP_SKILL_INFO` | Any value except `0` shows each side's last move kind, id and strike priority in Sparring. USA 3.0 only. Off online. |
| `RECOMP_AUDIO_GAIN` | Master gain from 0 to 1, default 1. 0 or an invalid value mutes output. |
| `RECOMP_JUKEBOX` | The Jukebox's folder: albums (`<album>/tracks.txt`), `doa3/names.txt` and `assignments.txt`. Default `jukebox` beside `private/`. Assignments replace the game's music from the `Z:` cache's `bgm.afs`, offline only (`recomp-runtime/jukebox.h`). |
| `RECOMP_D3D_FOG` | `0` disables the host table-fog model, for before/after comparisons. |
| `RECOMP_D3D_WATER` | On by default. `0` (the launcher's Water on Original) keeps the game's own Forest and Beach water and DOATEC HK ground without the host's additions (moving waves, reflections, caustics and sun glints; [water](doa3-d3d-draw.md#water)). |

The swimsuit switch reads `RECOMP_DOAXBV_DISC` and `RECOMP_COSTUME_PACK`;
`run_game.sh`, `Launcher.exe` and `DOA3.exe` set both when a DOAXBV disc is chosen. See
[DOAXBV swimsuits](doaxbv-swimsuits.md) for those and its other options.

The launcher does not set these:

| Variable | Effect |
|---|---|
| `RECOMP_D3D_HDR=0` | SDL_GPU on Vulkan only: keeps the SDR swapchain on a Windows HDR window instead of presenting through scRGB. Unset or any other value means on. |
| `RECOMP_D3D_SHARPEN` | AMD FidelityFX CAS sharpening from 0 to 1, applied after anti-aliasing and before gamma. Unset or 0 turns it off. |
| `RECOMP_D3D_INTERP_LOG=1` | Every 60 interpolated game frames, logs the totals for draw matches, camera cuts and draws that cannot be interpolated. |
| `RECOMP_D3D_REPLAY_CACHE=0` | Disables multi-pass geometry and state caching during frame interpolation, for A/B testing. |

### Select screens

All three stay off online, in SyncTest
and in input logs, where every run must pick alike
([select map](doa3-select.md#host-hooks)).

| Variable | Effect |
|---|---|
| `RECOMP_CPU_RANDOM_COSTUME` | `1` dresses CPU opponents in Story, Time Attack and Survival (single and tag) in a random costume from those the select screen offers, where the game would give their default one; Story's special picks stay. |
| `RECOMP_RANDOM_STAGE_DEFAULT` | On by default: a fresh Stage Select opens on Random in every mode. `0` keeps the game's third row. |
| `RECOMP_REMEMBER_PICKS` | `1` starts each pad's Character Select on the character and costume row it last confirmed, and Stage Select on the last stage confirmed (not Random), kept in `private/last-picks.json`. A character still locked, or a costume row not earned, keeps the game's default. |

### Unlocks

| Variable | Effect |
|---|---|
| `RECOMP_UNLOCK_ALL` | On by default: every costume tier and the extra characters are offered, and the next auto-save keeps them. `0` leaves them to be earned. A save made while it was on stays unlocked, so a fresh start also needs a new save: with the game closed, move `DOA3SAVE.DAT` out of the play folder's `.recomp-storage/partition1/TDATA/<title ID>`. Online play, replays, SyncTest and input logs always unlock. |

### PC Settings page

PC SETTINGS in Options, QUICK SETTINGS in the pause and Sparring menus, F4, or
Back held with Start open it in the game (`recomp-runtime/pc_settings_menu.cpp`;
the menu rows are in [the menus that open PC Settings](doa3-settings-menus.md)).
Its settings are one table in `recomp-runtime/pc_settings.cpp`: a row's page,
label, `private/launcher.json` key, variable and choices, whether online play
hides it, and how it applies while the game runs. A new setting is one row
there; `Apply::NextStart` needs no other code.

The runner reads `private/launcher.json` when it starts and sets the variables
of the keys not already supplied in the environment (including direct-run and
`tools/play.ps1` fallbacks for `fps` and `vrr`, which launchers also pass on;
the Windows launcher always sets those two, replacing a value set by hand):
`sharpen` (`off`, `low`, `medium`, `high`), `fps` (`60`, `120`, `180`, `240`),
`vrr`, `keyboardPort` (0-3), `socd` (`neutral`, `up`, `last`, `off`),
`stickDeadzone` (`0`, `10`, `15`, `20`, `25`, `30`), `unlockAll`,
`randomCpuCostumes`, `randomStageDefault`, `rememberPicks`, `koReplay`
(`original`, `dynamic`), `titleCategories`, `comboDamage`, `criticalStun`,
`lifeBarColour`, `lifeBarCustom`, `frameData`, `frameMeter`, `holdFeedback`
and `skillInfo`. So a variable set by hand wins over the file.

The page writes only the keys it changed and keeps the rest; it leaves a file
it cannot parse alone and says so. It never opens in a replay, an input log or
SyncTest. While it can open, the game gets a pad's Back press 12 input samples late,
so Back + Start does not also act in the game.

## Test harness

| Variable | Effect |
|---|---|
| `RECOMP_UNPACED=1` | Skips host waits by advancing the shared guest clock, so the game runs as fast as the CPU allows. The window title ends in "(unpaced)". Audio drops buffers. `tools/play.ps1` clears it. |
| `RECOMP_WATCHDOG_MS` | After this many milliseconds, samples registers, dispatch frames and the guest stack from a host thread, then stops. `tools/play.ps1` clears it. |
| `RECOMP_PERF_COUNTER=1` | Shows FPS and frame time in the window title and reports late frames. A `recomp pacing` line each second also gives the slowest game frame, the time spent waiting on the render thread, and draws per second and per frame. |
| `RECOMP_HEADLESS=1` | macOS and Linux: hides the window, for scripted runs. |
| `RECOMP_UNIMPL_TRAP=1` | Stops at the first untranslated instruction reached. Without it the first 32 are reported and run as no-ops. |
| `RECOMP_SAVE_SHORT_WRITE_AT`, `RECOMP_SAVE_INTERRUPT_AFTER_WRITE` | Save fault injection: shorten, or interrupt after, save write number N (1-1024). |
| `RECOMP_RAM_DUMP_AT` with `RECOMP_RAM_DUMP` | Writes the game's 64 MiB of guest RAM to that file at the given frame (1 or later), to locate a desync that `--ram-hash-log` reports. |

## Netplay

Online play is described in [Rollback netcode](rollback-netcode.md). The
Versus menu needs none of these; they start a session from the command line
or test one.

| Flag or variable | Effect |
|---|---|
| `--netplay-host <port>` | Waits up to 10 minutes on that UDP port for a joiner, asks the router to forward it with UPnP, then plays one session from boot with both players walked to Versus character select. Stops with exit code 4 when the session ends. |
| `--netplay-delay <frames>` | The host's input delay, 0-8, default 2. The joiner adopts it. |
| `--netplay-join <host>:<port>` | Calls a host for up to 2 minutes, then plays its session. |
| `--replay <file>` | Plays a session's `.dr3r` replay (sessions keep them in `.recomp-storage/replays`) with the same build; stops with `replay:end`. |
| `RECOMP_ROLLBACK=loopback` | From swap `RECOMP_ROLLBACK_START`, port 0 plays generated pads that arrive `RECOMP_ROLLBACK_LAG` frames late (default 4, at most 8). |
| `RECOMP_ROLLBACK=udp:<local port>:<peer host>:<peer port>` | The same against another runner; `RECOMP_ROLLBACK_PLAYER` (0 or 1) and `RECOMP_ROLLBACK_DELAY` must suit both sides. |
| `RECOMP_NETPLAY_SKIP_HIDDEN_DRAWS=0` | Runs audited pure-draw game functions on frames rollback runs again, instead of skipping them. On by default. No DOA3 function is bound yet ([rollback-netcode.md](rollback-netcode.md#hidden-draw-skips)). |
| `RECOMP_ROLLBACK_FRAMES` with `RECOMP_ROLLBACK_DUMP` | At that session frame every pad is confirmed, guest RAM goes to the file without the ranges SyncTest ignores, and the runner exits 0. Also stops lobby sessions and replays. |
| `RECOMP_SYNCTEST=1` or `loop` | Saves the frame at each Present or Swap from swap `RECOMP_SYNCTEST_START`, runs `RECOMP_SYNCTEST_FRAMES` frames, rewinds, runs them again and compares; `loop` keeps checking. Turns on the deterministic clock. |

The menu keeps its settings in `.recomp-storage/netplay.txt`: the
player's online name, input delay, port, network display, the last host
joined, public or private rooms, a matchmaker `host:port` (empty for the
default), this install's random player ID and the players it blocked.

## Capture

| Variable | Effect |
|---|---|
| `RECOMP_D3D_FRAME_DUMP` | Writes the back buffer to this BMP path. `_AT` picks the first present (default 1), `_COUNT` a burst of numbered frames (default 1), `_INTERVAL_MS` spaces them in host time. |
| `RECOMP_D3D_DRAW_CAPTURE` | Writes one present's draw inputs to this path. `_AT` names the present; with `_AT=0`, `_TRIGGER` names a file whose appearance starts the capture. `_FVF` captures the first draw with that vertex format. |
| `RECOMP_D3D_PROGRAM_TEXTURE_DUMP` | Path prefix for textures used by programmable draws, gated by the draw-capture trigger. |
| `RECOMP_AUDIO_CAPTURE` | Records the final mix to this new file as IEEE-float WAV. An existing file is never overwritten. |
| `RECOMP_AUDIO_DUMP` | macOS and Linux: as `RECOMP_AUDIO_CAPTURE`, but overwrites. |
| `RECOMP_AUDIO_TRACE` | Logs DirectSound calls, including 3D position updates. |
| `RECOMP_INPUT_TRACE` | Logs host controller input. |

## Investigation traces

These were added for single investigations and are kept for reuse:
`RECOMP_FAULT_TRACE` (host stack on a guest fault), `RECOMP_WATCH` (hex guest
address whose writers are reported; `RECOMP_WATCH_HITS` sets how many,
default 40; it disables the fast memory path), `RECOMP_XFORM_DUMP_AT`,
`RECOMP_D3D_SLOTTRACE`, `RECOMP_D3D_RTTRACE`, `RECOMP_D3D_WHOCALLS`,
`RECOMP_D3D_YTRACE`, `RECOMP_D3D_YTRACE_DRAW`, `RECOMP_FIBER_FPU` and
`RECOMP_FIBER_WAIT` (code addresses on a fiber's stack each time it yields
from a new place; finds a task that waits forever).

`RECOMP_SPINPROBE`, `RECOMP_REPOST`, `RECOMP_D3D_VIEWSEL` and
`RECOMP_D3D_VIEWARG` came from DOAXBV and read DOAXBV addresses;
`RECOMP_REPOST` also changes behavior. `RECOMP_USER_MUSIC` and
`RECOMP_MUSIC_SHUFFLE` belong to DOAXBV's custom soundtrack, which DOA3
does not have.

`RECOMP_FORCE_COSTUME=<P1>[,<P2>[,<P1's partner>[,<P2's partner>]]]` puts
those costumes on at every offline battle start, whatever was picked (USA and Japan). `kas17` is a
save costume by its file name and `kas@3` the disc's costume 3; an empty
entry keeps the pick. The character changes with the costume.

`RECOMP_COSTUME_CHECK=1` (USA and Japan) follows player 1's costume through a
fight; `;` separates the entries of `RECOMP_FORCE_COSTUME`, and a rematch
starts each next one. Without an input flag it plays port 0 itself: it walks to
Versus against the CPU and stands still. It checks every draw whose index list
lies in the loaded `.xpr`: the vertices must come from the same part's buffer
in that file, no index may reach the part's vertex count, and no vertex may be
infinite or, shadows aside, more than 1.1 from the nearest bone. `dropped`
counts the draws of a part that left the body whole after a hit, as glasses do.
`moving` counts the parts whose vertices the game rewrote (seams and cloth). It
saves a screenshot 30 presents into the fight, 5 after the first lost life and
4 after the body drops, prints `recomp costume-check:` lines with the counts
(`result`, or `timeout` after 5,400 presents of fighting), and stops the run
with `costume-check:done` after the last entry. The first 24 faults are printed
in full, and so is every model load. Only the frames around a screenshot are
drawn, so the window stays black for most of the run.

## Runner flags

| Flag | Effect |
|---|---|
| `--xbe <path>` | The `default.xbe` to run; its folder is the disc root. Required. |
| `--vsync` | On Direct3D 11 and macOS Metal, stops `RECOMP_UNPACED=1` from turning swap-chain synchronization off. It does not override VRR, guest fast-forward or a Direct3D 11 display under 60 Hz. Normal runs are synchronized already; Linux and Windows Vulkan prefer MAILBOX. |
| `--expect-stop <id>` | Marks the run a match when it stops with this stop ID. |
| `--milestone-log <path>` | Appends the stop ID, result and kernel-call count to this file. |
| `--stop-at <id>` | Stops cleanly at a named boundary. The boundaries live in DOAXBV-bound adapters, so DOA3 does not reach them yet. |
| `--input-start-pulse-at <poll>`, `--input-a-pulse-at <poll>` | Presses START or A at that controller poll. Repeatable. |
| `--input-buttons-at <poll>:<hexmask>` | Presses digital buttons: `0x01`-`0x08` D-pad, `0x10` START, `0x20` BACK, `0x40`/`0x80` thumb clicks. Higher bits are refused. |
| `--input-analog-at <poll>:<index>:<value>` | Presses an analog button: 0 A, 1 B, 2 X, 3 Y, 4 Black, 5 White, 6 left trigger, 7 right trigger; value 0-255. |
| `--input-host-after-poll <poll>` | Hands input to the real controller after that poll. |
| `--input-wait-after-poll <poll>` with `--input-resume-file <path>` | Pauses the script after that poll until the file exists. |
| `--input-paused-analog-file <path>` | While paused, reads one press from this file and deletes it. |
| `--input-record <path>` | Writes every controller sample to an input log and runs on the deterministic clock. Combines with scripted input. |
| `--input-replay <path>` | Feeds the game from an input log instead of a controller. Stops with `input-replay-end:<frame>` when the log runs out, `input-replay-short:<frame>` when it ends partway through a record, or `input-replay-desync` when the game polls a frame or port the log does not have. |
| `--ram-hash-log <path>` | Writes one line per presented frame: frame, swap count, guest clock, clock reads, then a hash of each 4 MiB of guest RAM. Two runs that should match are compared line by line. The runner refuses a path that names the input log or `RECOMP_RAM_DUMP`. |

Any input flag replaces live controller input with the script.
A poll is one sample of one port. Each port is sampled once per presented
frame, or once per 60 Hz frame of guest time while nothing is presented, so
a poll number counts frames per port, not `XInputGetState` calls.

Recording or replaying switches guest time to a counter that advances only
when the game waits, by exactly the time it waits for. Pacing to 60 Hz is
then host-side only, the system clock starts at 2001-11-15, every file time
reads as that date, and DirectSound cursors move on the game thread.
Controller ports are sampled the same way in
every mode. A guest loop that spins on the clock without waiting never sees
time move, so the watchdog stops it.
