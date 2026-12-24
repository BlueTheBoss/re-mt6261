# Design — Lava A3 hybrid UI (128×160 RGB565)

**Status (2026-12-14): the `ui_overhaul/` proposal is implemented in
firmware.** The shell now ships the chosen screens — H3 giant-date
Home, S4 boot-log startup, live-preview theme switcher, and the v8
apps (Alarm, Authenticator, Pomodoro) — on the previous engine
(PSRAM backbuffer, diff-suppressed flush, scene stack). Simulator
shots in `simulator/out/` are the visual ground truth for what is on
the panel; the mock gallery in `ui_overhaul/out/` records what was
proposed and where firmware diverged (see `ui_overhaul/README.md`).
Line references below were grepped from the code on disk during this
docs pass; parallel agents were still editing `ui_shell.c` and
`simulator/main.c`, so cite by function name if a line has drifted.

## Files (all in `firmware/services/` unless noted)

| File | Role |
|---|---|
| `ui_core.h/.c` | Renderer: PSRAM backbuffer (40,960 B) + snapshot + on-screen mirror in `.psram_bss`, dirty-rect coalescer (max 4, >65% collapses), **diff-suppressed flush** (`ui_flush_dirty_diff`: unchanged frames cost zero bus time; changed frames push only differing row runs in yielding bands), clip stack (depth 4), view offset for transitions, **20 themes** (`UI_THEME_COUNT 20`, `ui_core.h:22`; table at `ui_core.c:151`, Mono Ice first), MICRO/BODY/HERO bitmap fonts (see §Fonts), hard-shadow card/button primitives, chamfer/Bayer/2-bit-AA primitives, gamma backlight fade, FB audio/haptic sequencer, motion core (ease-out/inout/spring Q8 curves, `ui_glide_t` focus glide, `ui_press_step` press physics, boot timing API, progress/segment bars) |
| `ui_input.h/.c` | Key FSM (PRESS/REPEAT/LONG/RELEASE, 12 s stuck guard, 16-slot ring) + multi-tap T9 engine with symbol picker |
| `ui_power.h/.c` | Battery gauge (2 s samples, EMA `(7f+r)/8`, −120 mV charge offset, OCV LUT 3400–4180 mV, directional hysteresis), ACTIVE/DIMMED/SLEEP timeouts, sequenced panel sleep/wake, first-click wake/swallow law, lock flag, clean shutdown, safe mode, two-sector CRC `sys_cfg_t` append journal (factory defaults: `theme_idx = 0`, 12-hour clock — see §Clock), **KPLED single owner** (`ui_set_kpd_led_mode` AUTO/ON/OFF) |
| `ui_shell.c` + `ui_app.h` | Scene stack (max 8, 140 ms slides with incoming-strip masking), chrome (status bar / 130 px viewport / softkeys), all screens incl. H3 Home, S4 boot-log, `SCENE_THEME` switcher, Alarm/Authenticator/Pomodoro scenes, overlays (toast, banner, OSD, firmware-update card, modals, Files sheet, quick sheet, power menu), background services (torch/wav state read by Home; the Clock Hub registers the Home TIMER row provider for stopwatch/countdown/Pomodoro), USB screenshot (yielding), panic screen. Keeps the `ui_app_init/tick/on_kpd` glue `main.c` calls |
| `alarm.h/.c` | Alarm entries + next-fire computation (pure logic, host-testable; see §Alarm) |
| `auth2fa.h/.c`, `sha1.h/.c` | TOTP authenticator entries: base32 decode, RFC 4226 HOTP / RFC 6238 TOTP (SHA-1, 30 s step, 6 digits) over hand-rolled SHA-1/HMAC (see §Authenticator) |
| `pomodoro.h/.c` | Pomodoro phase machine (pure logic, caller-supplied ms clock; see §Pomodoro) |
| `bus.h/.c` | Static message bus + cooperative service registry: fixed-size PSRAM message pool, channel multicast/unicast, topological service init/deinit (§Message bus below) |
| `settings.h/.c` | Keyed get/set over `sys_cfg_t` with UI-matched clamps, append-only NOR persistence and `BUS_CH_CFG` change broadcasts |
| `firmware/tools/gen_font.py` | Host-only generator that rasterizes JetBrains Mono Bold into the `font_micro`/`font_body`/`font_hero` tables in `ui_core.c` — regenerate, never hand-edit the tables |

Rules honored in the UI files: zero `float`/`double`, zero
`malloc`/`free`, zero `delay_ms()` in UI paths (grep-checked
2026-12-14), idle draw rate 0 FPS (redraw only on state/animation
change; unchanged recompositions skip the LCD bus via the diff flush).

## Message bus & services

`services/bus.h` is the in-firmware replacement for MuditaOS-style
service threads: MT6261 has 4,608 B of FreeRTOS heap and a
cooperative scheduler, so there are no per-service threads and no
heap messages.

- **Messages** are fixed 12-byte `bus_msg_t` records from a static
  16-slot pool in `.psram_bss`. `ch` is a channel bitmask
  (`BUS_CH_CFG/UI/POWER/AUDIO/LOG/NOTE`), `to` selects unicast
  (`BUS_TO_ANY` = multicast by channel), `kind` is per-channel, and
  `a`/`b` carry the payload.
- **Services** are static `svc_desc_t` entries (`name`, `deps`
  bitmask, `init`, `deinit`, `on_msg`) registered by the composition
  root (`main.c`) and initialized in topological order; a failed init
  is logged and its dependents are skipped. Deinit runs in reverse
  init order.
- **Dispatch:** `bus_pump()` on the UI task drains the pool. A pump is
  bounded to the messages queued when it starts, so a handler that
  republishes cannot spin the loop.
- **Rules:** handlers are short and non-blocking (no `delay_ms`, no
  SD/USB I/O, no nested pump); they run on the UI task stack, so they
  may touch the LCD/audio APIs. Never publish from an ISR. The kernel
  is cooperative, so publish/pump need no locks.
- **First user:** the keyed settings service. `settings_set()` clamps
  to the Settings-UI range, skips unchanged values, persists through
  the NOR config journal and broadcasts `BUS_CFG_CHANGED` (a = key,
  b = value); the shell subscribes and reapplies the config, which
  also makes the USB `set`/`get` commands live.

## Scene/app contract

`services/scene.h` is the seam that retires the monolithic
`ui_shell.c` incrementally:

- **Scene ids** (`SCENE_*`) live in `scene.h`, shared by the shell and
  the app modules.
- **`scene_ops_t { id, name, enter, leave, draw, key, soft }`**: an app
  module under `firmware/apps/` implements the hooks it needs. The
  shell dispatch consults the registry *before* its own switch
  (`top_app()` in `ui_shell.c`), so a registered app needs no edits in
  the shell. `soft(which)` labels the three softkeys.
- **Registry:** `services/scene.c` has room for `SCENE_COUNT` registered ops
  (`scene_register` rejects duplicates/invalid ids). It is fed by the
  app manifest `apps/apps.c` (`apps_register_all()`, called from
  `main.c` after `scene_init()` and by the simulator).
- **`services/ui_internal.h`**: the only shell statics apps may use --
  text/format helpers and `ui_request_redraw()`. Everything else comes
  from `ui_core.h`, `ui_input.h` or `ui_power.h`.
- **Layering:** apps -> services only. `main.c` (composition root)
  includes the manifest; the shell only knows the registry.
- **Regression gate:** a pure move must leave every simulator shot
  byte-identical (103 PPMs compared after the Calculator split).

## Look & motion (as implemented)

- **Status bar** (`draw_status_bar`, `ui_shell.c:1293`): `bar_bg`
  fill, ink underline as the bar's last row, 1 px rim highlight at
  y=14 under it. **No wordmark and no clock/SD icons in the bar** —
  only an optional numeric readout right-aligned at x=96
  (`bat_readout`: `%` or `mV`, default `%`), a charging bolt, and the
  4-segment battery icon at (104,3) (done=ok, charging=accent rising
  fill, ≤5% err blink at 1 Hz). (A stale header comment in
  `ui_core.h` still describes the old theme order; the table in
  `ui_core.c` plus `ui_cfg_defaults` are authoritative.)
- **Home = H3 giant-date** (`draw_home`, `ui_shell.c:1508`):
  no app tiles, mascot, or instructional/hint text anywhere.
  Top row: time in FONT_BODY at left (`7:07` in 12-hour default),
  muted `:SS` seconds and accent2 `AM`/`PM` beside it, battery
  segment bar only (8 segments) at right — no duplicate % here.
  Giant day numeral in FONT_HERO at left with month (FONT_BODY,
  accent), year and weekday (FONT_MICRO, muted) stacked beside it,
  hairline rule, then three label/value rows with hairlines:
  `TRACK` (`PLAYING` accent2 / `PAUSED` / `NO TRACK` from the wav
  player state), `TIMER` (running Pomodoro remaining first, then
  countdown, then stopwatch elapsed, else `--:--`; accent2 while
  counting), `TORCH` (`ON` in ok colour / `OFF` muted). Centre
  softkey is **APPS** (opens the launcher drawer; OK/CALL/LSK do the
  same), right softkey **MORE** opens the quick sheet. Configured
  D-pad shortcuts still launch their app directly; unconfigured
  D-pad presses bump feedback.
- **Boot = S4 boot-log** (`draw_boot_screen`, `ui_shell.c:8460`):
  no emblem/mascot. `KOZO OS` heading (FONT_MICRO, accent2) + rule,
  then BIOS/MEMORY/DISPLAY/STORAGE/UI rows with dotted leaders to
  right-aligned values (BIOS `V2.0`; MEMORY/DISPLAY `OK`; STORAGE
  `OK`/`--` by SD mount; UI shows the live eased %), an 18-segment
  progress bar + block cursor, and an `ARMEVOX` footer. Total
  `ui_anim_ms(1100)` (1100 ms Smooth / 550 ms Reduced / instant
  Off); any held key skips it and keys are gated behind it. The
  status bar still draws above the boot viewport; softkeys are
  suppressed while booting.
- **Launcher/drawer** (`draw_launcher`): accent `APPS` header card
  + 5 visible rows at **20 px pitch** (rows start y=40), 16 px icons,
  FONT_BODY names, `>` on the focused row, gliding accent pill,
  scrollbar. LEFT/RIGHT (and `*`/`#`) page by 5 rows; digit keys
  1–5 jump to the quick-launch assignment for that slot (RAM-only
  assignments, see Deviations).
- **Softkeys:** three 38×20 buttons at y138 over the surface strip
  at y144; empty label = plain strip, no pill. Centre softkey is
  accent-filled per scene convention and doubles as the primary
  action (label per scene in `soft_left/soft_center/soft_right`).
  Labels are clipped to the 38 px slot — two known shortenings:
  Authenticator list left = `LOAD` (opens import) and detail
  left = `DEL` (delete), where the mocks showed longer words.
- **Motion:** scene slides 140 ms (incoming strip bg-masked so the
  outgoing snapshot cannot ghost through glyphs), focus pills glide
  via the core spring glide (`ui_anim_ms(120)` spec), modal/sheet
  entrances slide +8 px over `ui_anim_ms(140)`. Overlay exits are
  **not uniform** — see the table in §Overlays. Home keeps a
  post-boot entrance redraw window (`HOME_ENTER_MS 220` +
  120 ms stagger in the tick checks); at rest the H3 layout is
  fixed-position.
- **Power visuals:** DIMMED fades to level 1, SLEEP fades to 0 then
  panel off after 320 ms, wake = panel on + 160 ms fade-up.
  Critical strip retitles to `CHARGING`/`CHARGED - FULL` (ok
  colour) while on charger. Battery segments round
  (`(pct*4+50)/100`, min 1).

## Clock

Twelve-hour is the factory default everywhere (Settings › CLOCK ›
`24H Clock` is opt-in): `SYS_CFG_FLAG_24H` (`ui_power.h:62`, bit 6)
is **clear** in `ui_cfg_defaults` (`ui_power.c:122-123`, commented
"12H default"), and `fmt_clock`/Home honour the flag — 12-hour mode
shows `7:07` + muted `:32` + `AM`/`PM`. Alarm times are always
shown/edited in 12-hour form with an AM/PM pill regardless of the
flag. Durations (stopwatch, countdown, Pomodoro) stay mm:ss.

## Themes & the switcher

Twenty themes ship in `ui_themes[UI_THEME_COUNT]` (`ui_core.c:151`
onwards), in this order: Mono Ice, Obsidian Amber,
Midnight Electric, Royal Cobalt, Abyss, Ultraviolet, Steel Slate,
Navy & Amber, Flipper Classic, Pocket Paper, CRT Phosphor,
Arctic Ice, Crimson Noir, Solar Ember, Forest, Sakura Dusk,
Gold Noir, Synthwave, Desert Sand, Blueprint. **Mono Ice (index 0)
is the factory default** (`theme_idx = 0` in `ui_cfg_defaults`,
`ui_power.c:113`; out-of-range indices sanitize back to 0).

Switching is a real scene, `SCENE_THEME` (`draw_theme`/
`key_theme`, `ui_shell.c:6625`/`6688`), entered from Settings ›
Theme (value cell shows the current full theme name; OK opens the
switcher, LEFT/RIGHT on the settings row still cycles + saves):

- **Live preview:** moving the cursor immediately calls
  `ui_theme_set(candidate)` and remounts — the whole UI behind the
  switcher re-themes. A preview strip names the candidate in full
  with its 4 key swatches (bg/surface/accent/accent2); each list
  row shows a short name (`THEME_SHORT`) plus the same swatches in
  that theme's own colours; the applied theme is marked with a
  filled square. Rows are 17 px pitch, 4 visible (no pill glide in
  the switcher — rows re-theme whole).
- **APPLY** (centre softkey / OK / CALL / LSK): writes
  `cfg->theme_idx`, `apply_and_save()`, pops back to Settings.
- **CANCEL** (RSK): `theme_cancel()` restores the pre-entry theme
  and pops back without saving. END in the switcher also restores
  the saved theme, then goes Home.
- LEFT/RIGHT (and `*`/`#`) page by 4 rows. `n/20` counting is shown
  as the header total `20`, not a `cursor/20` readout.

## Fonts

Bitmap tables in `ui_core.c`, rasterized offline from **JetBrains
Mono Bold** (OFL 1.1) by `firmware/tools/gen_font.py` (80 px
raster, cap-height-scaled downscale, thresholded; the generator
splices the tables into `ui_core.c` — table comments say
"do not hand-edit; regenerate instead"). Advances are unchanged
from the previous hand-authored fonts, so no layout shifted.

| Font | Cell / advance | Case behaviour | Charset |
|---|---|---|---|
| MICRO (`font_micro[95][5]`, `ui_core.c:1509`) | 5×7 glyphs, advance 6, line 9 | **Lowercase folds to uppercase** (`font_index_95`, `ui_core.c:1735`) — the table holds distinct entries but the index folds `a-z` to `A-Z` before lookup | Printable ASCII 32–126 |
| BODY (`font_body[95][9]`, `ui_core.c:1611`) | 6×7 glyphs in rows 1–7 of a 9-row cell, advance 8, line 12 | **Real case** (`font_index_body`, `ui_core.c:1747` — lowercase is not folded) | Printable ASCII 32–126 |
| HERO (`font_hero[17][11]`, `ui_core.c:1713`) | 7×11 source scaled to 14×22 with 2-bit AA softening, advance 16, line 24 | Digits/symbols only | `0123456789:.-/%V`; anything else advances blank |

**Macron status (in progress, checked 2026-12-14):** there are no
macron glyphs in the tables yet. Both 95-entry tables cover
printable ASCII only, non-ASCII bytes fall back to `?` per byte in
the index functions, and the brand string on the boot screen is
plain ASCII `KOZO OS` (`draw_boot_screen`). The mock name
"Kōzō OS" therefore renders as `KOZO OS` on device until macron
glyphs land (presumably via a `gen_font.py` table extension);
treat any macron rendering as not-yet-implemented as of this date.

## Settings & Files presentation

**Settings** (`draw_settings`, `ui_shell.c:2080`): grouped list
(DISPLAY/POWER/SOUND/CLOCK/INPUT/STORAGE/SYSTEM headers in accent2
MICRO, no header bars), **6 visible rows at the kept 20 px pitch**
(y = 18 + row×20; the proposal's 18 px pitch was not adopted here),
gliding accent pill (snap on page/scroll jumps >60 px). Values sit
in one reserved right-aligned column (right edge x=120); the label
column is capped to `value_x − 14` so they never collide.
Unfocused rows carry a 1 px hairline at y+17. Toggle values are
coloured text when unfocused (`ON` in ok colour, `OFF` muted) —
there are no filled toggle pills in settings rows. Bright/Volume
are stepper rows: `<` + 10-segment bar + `>` with the number kept
right-aligned. There is no separate DIAGNOSTICS subscene: `Bat
Diag` (POWER group) opens the About scene in its battery-diag
variant. SYSTEM contains About, Last Crash, Factory Reset,
Bootloader, Timezone, Reset Apps, Phone Mode, Lock PIN, and
Finish Setup; Last Crash opens a modal with the previous-boot
record when available.

**Files** (`draw_files`, `ui_shell.c:2254`): accent path header,
7 visible rows at 16 px pitch, gliding accent pill. Each row is a
16 px type glyph (directory / `.wav` music / generic file bitmaps
via `ui_blit_1bit`, replacing the old `BIN`/`DIR` text prefixes),
the name in FONT_BODY truncated with `~` **preserving the
extension** (`txt_trunc_ext`, `ui_shell.c:2217`:
`VERYLONGNAME.TXT → VERYLON~.TXT` style, 64 px budget), and a
MICRO size at right (`nB`/`nK`) for files only — directories show
no size. Unfocused rows carry a hairline. Subdirectory browsing,
whole-file Hex paging and sliding 4 KiB Reader windows sit behind
this list as before.

## Overlays & animation status

Entrance slides (+8 px / rise over `ui_anim_ms(140)`) exist on all
sheet/modal overlays. Slide-outs mirror the entrance for most
overlays (the closing-state pattern landed for the remaining
overlays during parallel shell-polish work on 2026-12-14; durations
below are as re-grepped at the end of this docs pass):

| Overlay | Entrance | Exit |
|---|---|---|
| Toast (`draw_toast_overlay`) | Slides up 132→124, 140 ms ease-out | Slide-out: expiry sets a closing state, slides back 124→132 over `ui_anim_ms(140)`, then clears |
| Files action sheet (`draw_sheet_overlay`) | +8 px rise, pill glide | Slide-out: `g_sheet_closing`, +8 px fall over `ui_anim_ms(140)`, then clears |
| Banner (`draw_banner_overlay`) | Slides down −2→16, 140 ms | Slide-out on expiry: 16→−2 (up) over `ui_anim_ms(140)`, then clears |
| OSD (`draw_osd_overlay`) | Static (no entrance slide) | Slide-out on expiry: dy+8 over `ui_anim_ms(120)`, then clears |
| Confirm modal (`draw_confirm_overlay`) | +8 px rise, 140 ms | Cancel paths slide out dy+8 over `ui_anim_ms(120)` via `confirm_close()`; the execute path closes instantly |
| Info modal (`draw_info_overlay`) | +8 px rise, 140 ms | Slide-out on close (any key): dy+8 over `ui_anim_ms(120)` |
| Quick sheet (`draw_quick_overlay`) | +8 px rise, pill glide | Cancel paths (RSK/END) slide out dy+8 over `ui_anim_ms(120)` via `quick_close_slide()`; scene-replacing execute paths keep the instant `quick_close()`. Persistent config saves only if a persistent value changed; unchanged opens, torch, and lock do not erase NOR. |
| Power menu (`draw_power_overlay`) | +8 px rise, pill glide | Slide-out: dy+8 over `ui_anim_ms(120)`, then clears |
| Shutdown card (`draw_shutdown_card`) | +8 px rise, 140 ms | Entrance only (no closing state; the shutdown proceeds) |
| Firmware update card (`draw_update_overlay`) | Static card while a USB self-update runs (progress bar + %, then UPDATING / DO NOT POWER OFF) | None: the device resets into the new image when the write completes |

All closing states finalize inside their draw function (clearing
`_on`/`_closing` when the slide completes) and re-arm `g_redraw`
while animating; Anim OFF (`ui_anim_ms` = 0) finalizes immediately.
Overlay dimming uses Bayer 2×2 only (no 4×4 gradient dither).
Scene transitions remain 140 ms slides with incoming-strip masking.

## Apps

Nineteen entries in the `APPS[]` drawer table (`ui_shell.c:829`):
Files, Signal, Settings, Stopwatch, About, Calculator, Countdown,
Calendar, Reader, Monitor, Input Lab, Torch Tools, Snake, Simon,
Music, Photos, **Alarm, Authenticator, Pomodoro**. (Scene ids,
icons and per-app comments in `ui_shell.c` are the source of truth;
Calculator/Countdown/Calendar/Reader/Monitor/Input Lab/Torch
Tools/Snake/Simon/Music/Photos predate the overhaul — Settings/
Files/Hex/Reader/Music roles and game logic carried over.)

### Alarm (`SCENE_ALARM` / `SCENE_ALARM_EDIT`)

Pure logic in `alarm.h/.c`: up to 8 entries (`ALARM_MAX 8`), each
hour/minute/weekday-mask/enabled + label (≤23 chars). Persistence
is a plain-text file on the SD root, **`/ALARMS.TXT`**, one entry
per line `HHMM DAYS LABEL ON|OFF` (`DAILY`, `MON-FRI`, `SAT-SUN`,
single days or comma lists; label optional in the 3-token form).
The list scene (`draw_alarm`, `ui_shell.c:7001`) shows cards with
time (always 12-hour `AM`/`PM`), label, repeat spec and an
ON/OFF pill (filled = ON, outlined = OFF), an `n ON` header count,
and a `+ ADD ALARM` row; LEFT/RIGHT on a card toggles enable +
saves immediately. The editor (`draw_alarm_edit`, `ui_shell.c:7116`)
has a FONT_HERO time with hour/minute focus underlines, an AM/PM
pill, a label field (opens the text scene), Mon–Sun weekday chips
and an ENABLE pill; LSK `SAVE` (or OK on the enable field) writes
the file. Firing (`alarm_tick`/`alarm_fire`): checks enabled +
weekday + hh:mm once per RTC minute, breaks through any scene or
the lock overlay (ring screen outranks lock in `draw_frame`),
wakes the panel/backlight if not ACTIVE, beeps 880 Hz every
1.8 s + `FB_NOTIFY`, and shows a full-screen ring screen
(HERO time, label). OK/CALL/LSK (centre `10MIN`) snoozes
**10 minutes** (600000 ms, toast `SNOOZED 10 MIN`); END or RSK
dismisses. Note: `alarm_next_fire()` exists in the pure-logic
layer (host-tested in `firmware/tools/test_apps.c`) but the shell
does **not** currently surface next-alarm in the Home `TIMER` row —
that row shows Pomodoro/countdown/stopwatch only.

### Authenticator (`SCENE_AUTH` / `SCENE_AUTH_IMPORT` / `SCENE_AUTH_DETAIL`)

Pure logic in `auth2fa.h/.c` (+ `sha1.h/.c`): up to 32 entries,
issuer ≤19 chars, account ≤31, secret ≤48 raw bytes decoded from
base32 (A–Z2–7, padding optional). RFC 6238 TOTP (SHA-1, 30 s
step, 6 digits) from the RTC-derived UTC Unix time (`auth_unix_now`,
subtracting the `RTC_SPAR0` timezone offset set via `timesync` or
Settings › `Timezone`). Storage supports **`/AUTH.TXT`**
(`ISSUER ACCOUNT BASE32SECRET` or `otpauth://totp/...` lines) as
well as **Proton Authenticator `.json` exports** (`PROTON.JSON`,
`AUTH.JSON`, or first root `*.json`). The list (`draw_auth_list`)
shows issuer/account, the current spaced code (`123 456`), and an
8-segment remaining-time bar per entry; `*` toggles Move Mode to
reorder entries and persist to `/AUTH.TXT`. The import scene
(`draw_auth_import`) previews the detected file (`FOUND`/`MISSING` +
`n FOUND` / `n SKIPPED`); centre `IMPORT` replaces the in-RAM entry
set and saves to `AUTH.TXT`. The detail scene (`draw_auth_detail`)
shows the account, a **masked** secret (`********`), remaining-time
bar, and the unspaced 6-digit code in `FONT_HERO`; left softkey
`DEL` deletes via the confirm modal and saves `AUTH.TXT`.

> **Plaintext-secret warning:** secrets sit in `/AUTH.TXT` as
> readable base32 lines on the card, and the detail screen masks
> them — but as of 2026-12-14 there is **no on-device warning
> text and no PIN lock** anywhere in the Authenticator/About
> screens (grep-verified). Treat `AUTH.TXT` as plaintext secret
> material; a warning/PIN is a follow-up, not a shipped feature.

Codes also drift with RTC error — nothing in the scene flags an
unset/wrong RTC beyond the codes simply being wrong.

### Pomodoro (`SCENE_POMODORO`)

Pure logic in `pomodoro.h/.c`: FOCUS 25:00 → BREAK 5:00 →
… → LONG BREAK 15:00 after 4 focus sessions
(`POMO_CYCLE_LEN 4`); phases auto-advance on expiry and
`pomodoro_tick()` returns 1 exactly on the completion tick (the
shell beeps 880 Hz + `FB_NOTIFY` there). The scene
(`draw_pomodoro`, `ui_shell.c:7481`) shows a phase pill
(FOCUS accent / BREAK accent2 / LONG BREAK / READY), HERO
remaining mm:ss, `SESSION n OF 4`, 4 cycle segment blocks, a
next-phase line (`BREAK 5:00 NEXT` / `LONG BREAK NEXT` /
`FOCUS 25:00 NEXT`) and `DONE n` / `STREAK n` counters. Centre
softkey is START/PAUSE/RESUME, left is RESET (clears counters;
start-after-pause preserves them). **Home integration:** while a
Pomodoro phase is running, the Home `TIMER` row shows its
remaining time in accent2 with priority over countdown/stopwatch
(`draw_home`). There is no strip-flash on completion in current
code — completion is the beep + phase advance only.

## Hardware adaptations (where the spec met this board)

- **Backbuffer in PSRAM, not SRAM**: SYSRAM ends at `0x7000B000`
  (12 KB usable) — framebuffers + mirror + shell scratch live in
  the `.psram_bss` section (`boot/flash.ld` PSRAM region
  `0x80000–0x300000`, avoiding vectors at `0x0` and modem staging
  at `0x3FB000`), mapped lazily by setting `EMI_REMAP=3`. The
  superloop fallback build calls `irq_init()` for the same reason.
  **Rule:** any new shell static >~16 B goes to `.psram_bss`;
  small init-gated flags stay in SRAM (`.psram_bss` is `NOLOAD` —
  C initializers there are discarded, so PSRAM statics must be
  explicitly initialized after `ui_core_init()` maps the window).
  SVC stack assert margin was recorded at its 1024 B floor in the
  previous design pass — not re-measured in this docs pass;
  re-measure the UI task high-water mark on hardware after the
  384w bump before adding SRAM state.
- **Endianness**: `lcd_push_pixels()` sends native RGB565 hi-byte
  first, so `UI_LCD_BIG_ENDIAN` defaults to 0 and theme tokens are
  stored native (`ui_core.h:42-54`).
- **Backlight**: gamma LUT (0–10 → duty 0–255) maps to the 3-bit
  ISINK steps with ceil-to-step-1, so DIMMED (user level 1) is
  visible instead of rounding to off.
- **Panel sleep**: `0x28/0x29` sequenced with fades only. SLPIN
  (0x10)/SLPOUT (~120 ms) deferred — no proven sender exists in
  `hal/lcd.c` (see the sequencing note in `ui_power.h`); needs HW
  timing proof on both panels.
- **KPLED ownership**: `ui_power` is the sole writer in FLASH
  builds (AUTO = ACTIVE + 3 s activity hold; OFF in DIMMED/SLEEP
  in AUTO); kernel fault strobes still write it — corruption
  paths only. RAM diag builds keep the strobe.
- **HAL key enum renamed** `KEY_*` → `KPD_KEY_*`
  (`hal/keypad.h/.c`, `main.c`) so it can coexist with `ui_core.h`'s
  `ui_key_t` enumerators in one translation unit.

## Known deviations / not-yet-possible

- **NOR-backed settings persistence** uses the NOR driver and A/B
  sector layout verified on hardware on 2026-12-20. The newer append
  journal has simulator coverage for rotation and interrupted writes.
  `sys_cfg_save()` appends a CRC-protected record in one of two 4 KB sectors
  in `0x1FC000–0x1FE000`; ordinary setting changes call `nor_program` only.
  When the active journal fills, rotation erases the other sector only when
  it also has no free records, while the latest valid config remains in the
  active sector.
  The pool remains within `0x1FC000–0x200000`
  (relocated below the Winbond W25Q32JV PSL block-protect boundary at
  `0x200000`, `SR1=0x94`/`SR2=0x03`). With `.psram_text` placement on
  all write/unlock paths, single-SPI `sfi_go()` cleanup, and
  `SFI_PROG_CHUNK=64u`, `nortest` passed on device (`erase=0 nonff=0
  prog=0 rdiff=0 restore=0 match=1`). Override read-only with
  `make NOR_WRITE=0`. Alarm (`/ALARMS.TXT`) and Authenticator
  (`/AUTH.TXT`) persistence is separate SD text-file I/O. Digit
  quick-launch assignments remain RAM-only by construction (toast
  `RAM ONLY (NO SAVE)`).
- **Some exits still snap by design**: confirm-modal execute and
  quick-sheet execute paths close instantly (only their cancel
  paths slide out), and the shutdown card has no exit slide — see
  §Overlays.
- **SD writes are limited**: Files browses subdirectories, Hex
  pages whole files, Reader slides 4 KiB windows; the Files
  sheet's Delete/Rename/Save Log write via CMD24 + FAT/dirent
  updates, Alarm/Authenticator create their `.TXT` files, and
  Settings Format SD rebuilds the FAT32 volume (behind a
  confirmation). The owner confirms ordinary file writes work;
  the connected card is not spare, so do not run destructive write
  probes or format it. Files › Options includes **Copy**, **Paste**,
  and **New Folder**. Select a file and copy it, browse to the destination,
  then paste under an 8.3 name. Paste also works in the original folder
  with a different name. Existing names are protected. File copy runs
  in the background of the Files screen and can be cancelled.
- **USB mode** offers charge-only, CDC, and read-only SD mass storage.
  Choose Settings › Power › USB Mode › Mass Storage to expose the
  mounted FAT32 card to a computer. Switch back to CDC for the debug
  console and screenshots. Phone-side SD writes pause while storage
  mode is selected, including when the cable is unplugged. On-device
  enumeration and transfer still need testing.
- **Vibration**: FB vibe slots toggle the PMU VIBR LDO rail, but
  no motor is populated on this unit (STOCK_RE P5) — no felt
  effect (alarm/Pomodoro notify is beep-only in practice).
- **Audio**: the WAV/PCM path (`audio_wav.c` + Music scene) replays
  recovered stock DSP DM init tables and requests the PCM start state
  after route/ring setup. Hardware still leaves the DSP at INIT with
  no ring geometry and no music sound; `audio_beep()` remains the
  fallback. The Home `TRACK` row reflects WAV player state only.
- **Charge-done** uses a proxy (`charging && filt ≥ 4150 mV`):
  `mt6261.h` names no PMU charge-done bit.
- **Off-charge screen** can start with a charger attached and a
  low battery. The shell dims the panel after the initial charging
  screen, relights it on a key press, and powers down if the charger
  is unplugged while the battery is still below the exit threshold.
- **Last Crash** in the shell now reads the previous-boot snapshot
  via `prev_crash_info()` (exposed by `main.c` from `g_prev_crash_*`
  after clearing `.noinit` `crash_rec.magic`, so a crash is shown on
  the next boot without re-reporting on subsequent clean boots).
  `ui_panic_show` still has no caller yet.
- **T9/text entry**: FONT_BODY now renders real case and
  FONT_MICRO folds to uppercase (see §Fonts); live text prompts
  are numeric time/date, Files rename, and the alarm label.
  Bracket glyphs exist in the generated tables, but UI strings
  still avoid `[`/`]` where a 5 px glyph would crowd.

## PC simulator

`simulator/` (host-only, never linked into firmware) compiles the
real UI sources (`ui_core.c`, `ui_input.c`, `ui_power.c`,
`ui_shell.c`) against stub HALs, drives scripted key/battery/RTC
sequences through `simulator/main.c`, and screenshots exactly
what the LCD stub receives: `make -C simulator run` →
`simulator/out/*.png` (512×640) + `contact_sheet.png` +
`index.html`. At audit time `simulator/out/` held **103 scenario
PNGs + the contact sheet (97 PNG files)**: boot-log frame
sequence (`00_boot_00..05`), H3 Home (legacy `01_home_*` /
`02_home_*_right` filenames — names predate H3, content is the
current giant-date Home), per-theme Home shots,
`11b_theme_switcher`, launcher/settings transition + pill-glide
frame sequences (`29_drawer_in_*`, `30_settings_in_*`,
`31_ok_pressed`, `32_list_glide_*`), charge/lock edge cases,
Files sheet/Hex/Reader/Music flows, the ex-`NEW_APPS.md` apps
(`45_calc_*` … `77_format_done`), and the v8 apps (`78_alarm_list`,
`78b_alarm_toggled`, `79_auth_list`, `80_auth_detail`,
`81_pomodoro`, with simulator assertions on alarm count, auth
count and the first TOTP code). **In progress at audit
(2026-12-14, parallel simulator work):** additional scenarios
`78c_alarm_edit`, `79b_auth_import`, `79c_auth_imported`,
`82_alarm_ring`, `82b_alarm_after_ring` were being added to
`simulator/main.c` but had not yet landed in `out/` — re-run the
simulator before quoting a shot count. Use these shots to preview
every screen before flashing; they supersede the `ui_overhaul/`
mocks where the two disagree.
