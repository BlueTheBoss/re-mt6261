# UI Overhaul — Kōzō OS (proposal record; implemented in firmware)

**Status (2026-12-14): implemented in firmware.** This document began
as a decision artifact for review (adopt / reject / adjust per
screen); the chosen design then landed in `firmware/services/`
(`ui_shell.c`, `ui_core.c/.h`, `ui_power.c` + the Alarm/Authenticator/
Pomodoro services). The mock gallery below is now the *before*
record — where firmware and mocks disagree, the **simulator shots in
`simulator/out/` are the ground truth** for what is on the panel,
followed by the firmware code itself. Known divergences are listed
next; everything after that is the original proposal text, kept as
the record of what was decided.

## Firmware divergences from the mocks (2026-12-14)

Checked against the code on disk (`ui_shell.c`, `ui_core.c/.h`,
`ui_power.c`, `services/alarm.h`/`auth2fa.h`/`pomodoro.h`); parallel
agents were still editing shell/simulator code, so items marked
in-progress may have moved since — re-grep before relying on them.

- **Softkey labels `LOAD` / `DEL`:** the Authenticator list/detail
  left softkeys are shortened because the 38 px button slot clips
  longer words at FONT_MICRO advance 6 (`IMPORT`/`DELETE` do not
  fit). Mock screens 57–59 show the long forms.
- **Auth detail hero code is unspaced:** detail shows `123456` in
  FONT_HERO (a 7th space glyph clips the 120 px card); list and
  COPY-toast formats keep the space (`123 456`).
- **ASCII `KOZO OS` — macron glyphs pending:** firmware font tables
  are JetBrains-Mono-derived bitmaps covering printable ASCII only
  (`firmware/tools/gen_font.py` → tables in `ui_core.c`; MICRO
  folds uppercase, BODY keeps real case, HERO is digits/symbols).
  No macron glyphs had landed as of 2026-12-14, non-ASCII bytes
  fall back to `?`, so the boot heading renders `KOZO OS`. The
  mock spelling "Kōzō OS" is the intended name, not yet the
  on-device one.
- **Settings pitch kept at 20 px** (proposal said 18 px pitch /
  6 rows everywhere): firmware Settings is 6 rows at 20 px;
  **Launcher pitch is likewise 20 px** (5 visible rows). Files
  rows are 16 px, theme-switcher rows 17 px — there is no single
  pitch in firmware.
- **Home/Boot primaries shipped as chosen:** H3 giant-date Home
  (no peek rail, mascot, counter or dots; TRACK/TIMER/TORCH rows,
  centre `APPS`, right `MORE` = quick sheet) and S4 boot-log
  (heading `KOZO OS`, not `BOOT`; `ARMEVOX` footer right-aligned).
  The v4 peek-rail/mascot concepts further down this file were
  superseded and never shipped.
- **Themes:** 20 ship in firmware with **Mono Ice at index 0 as
  the factory default** — not the proposal-era default candidate
  (Midnight Electric, variant A below). Obsidian Amber is index 1.
  The switcher is live-preview (`SCENE_THEME`: move re-themes,
  APPLY saves, CANCEL/RSK restores).
- **Alarm:** snooze is **10 minutes** in firmware (centre softkey
  `10MIN`), not 9 as specced below; the ring screen outranks the
  lock overlay and wakes the panel from DIMMED/SLEEP. Next-alarm
  is *not* shown in the Home TIMER row (`alarm_next_fire()` lives
  in the pure-logic layer, host-tested only) — TIMER shows
  running Pomodoro → countdown → stopwatch.
- **Authenticator storage:** firmware stores secrets in
  **`/AUTH.TXT`** on SD (plain `ISSUER ACCOUNT BASE32SECRET`
  lines, re-encoded on save), not the specced `/AUTH.DB`. The
  detail screen masks the secret (`********`), but there is **no
  on-device plaintext warning and no PIN lock** as of 2026-12-14
  (grep-verified) — treat `AUTH.TXT` as plaintext secret material.
- **Settings details:** toggles are coloured `ON`/`OFF` text, not
  filled pills; steppers exist only on Bright/Volume. There is no
  `SYSTEM > DIAGNOSTICS` subscene — `Bat Diag` opens the About
  scene's battery variant and the SYSTEM group is inline.
- **Overlay slide-outs:** entrances slide in everywhere; exits
  mirror them (closing-state pattern) for toast, Files sheet,
  banner, OSD, info modal and power menu, and on the *cancel*
  paths of the confirm modal and quick sheet (their execute paths
  still close instantly, and the shutdown card has no exit slide).
  The remaining slide-outs landed during parallel shell-polish
  work on 2026-12-14 — re-grep `_closing` in `ui_shell.c` for the
  current per-overlay status and durations (exits are
  `ui_anim_ms(120)` for the +8 px sheets/modals, 140 ms for
  toast/Files sheet/banner).
- **App set is 19, not 16:** Alarm, Authenticator and Pomodoro
  (the v8 spec below) shipped alongside the original set.
- **Clock:** 12-hour is the firmware default (`SYS_CFG_FLAG_24H`
  clear at factory; Settings › CLOCK › 24H Clock opts in), as
  specced in the v8 section.

## Direction (chosen 2026-12-13)

- **Refine brutalist** — keep hard-shadow cards, ice-blue-on-deep-navy, boxy
  primitives; fix execution (type, spacing, icons, contrast, motion).
- **Redesign shell screens, keep the engine** — `ui_core` renderer
  (PSRAM backbuffer + diff flush), `ui_input` FSM/T9, and `ui_power`
  state machine are untouched if adopted. Changes land in
  `ui_shell.c` draw functions + icon bitmaps + theme token data.
- Pain points targeted: dated look, clunky navigation, hard-to-read
  text, janky/snap motion.

## How to view / re-render

```sh
python3 ui_overhaul/render.py          # regenerates out/*.png (mock shots)
                                       # + out/contact_sheet.png + index.html
xdg-open ui_overhaul/index.html        # gallery site (before/after + all screens)
# or serve (repo root, so ../simulator before-shots resolve):
python3 -m http.server 8000 --directory .   # then http://localhost:8000/ui_overhaul/
```

All mockups are drawn at true device geometry (128×160, rendered ×4).
Typography approximates firmware roles: `F_HERO`→FONT_HERO (digits),
`F_BODY`→FONT_BODY, `F_MICRO/F_SMALL`→FONT_MICRO. Bars/labels that fit
here fit on the panel; hex rows deliberately stay dense-class.

## What's new vs current UI (proposal — historical; see divergences above for what shipped)

| Area | Change |
|---|---|
| Home | Hero clock (full-width card makes FONT_HERO fit), peek-rail app rail (neighbours crop at edges) replacing sliding 3-tile window, `n/16` counter replacing 16 dots, softkeys `APPS\|OPEN\|MORE` (torch moves to quick sheet, RSK=Back everywhere) — all superseded by H3, see divergences |
| Settings | Reserved right-aligned value column (steppers only on focused row, value never moves), toggle pills (filled=ON, outline=OFF), debug rows grouped into new `SYSTEM > DIAGNOSTICS` subscene |
| Files | Type glyphs replace `BIN/DIR` text prefix, 9px row names, `~` truncation preserving extension (`VERYLON~.TXT`), no `0B` for directories, size column never collides |
| Overlays | Sheets/modals designed for symmetric slide-in **and** slide-out (no snap-close); confirm modal keeps Cancel-focused-by-default; power menu Cancel is last/plain |
| Motion rules | Scene 140ms, sheets 120/100ms, pill glide 120ms; Home entrance stagger only on cold boot; key-caused frames bypass 16ms coalesce |
| Discoverability | New About → Controls screen documenting hold-* (lock), hold-# (mute), hold-LSK (quick), hold-END (power) |
| Tokens | `muted` lifted vs current `0x7BCF`; `accent2` cyan reserved for telemetry; 20 themes shipped in firmware with Mono Ice (index 0) as factory default |

Unchanged in the firmware implementation: game logic, SD/Hex/Reader/
Music/Photos roles, boot/lock/power state machines, drivers. The app
set grew during implementation (16 at proposal time, 19 in firmware
after Alarm/Authenticator/Pomodoro). Optional later follow-up (not in
this proposal): unify file viewers under Files.

## v2 polish pass (creative additions, rendered)

- **Focus language:** HUD corner brackets on every focused element
  (colour-independent), centre softkey always accent-filled,
  letterspaced section tags.
- **Living details:** Home strip mascot reacts to state (sleepy `z` /
  focused / star-eyed torch); firmware-phase animations noted in the
  gallery: blinking clock colons, charging segment-chase + chevrons,
  Snake food pulse ring, Music EQ bars driven by playback position,
  phosphor persistence trails in Signal.
- **Texture:** dithered edge-fade over Home peek tiles, dithered
  night-sky + crescent on lock screen — ordered patterns only, no
  gradients (matches the existing Bayer primitives).
- **Files marquee:** focused long filename scrolls (screen 35).
- **Volume OSD:** transient centre card (screen 36).
- **Calendar:** weekends dimmed.
- Noted for firmware phase (needs sprite/snapshot path, not a static):
  shared-element launch — tapped app icon grows from tile to header.

## Home & boot (v4)

**Home (screen 02, primary):** dashboard hero — time left, battery
%+segment bar right, date + SD/AUX status chips bottom-left of the
same card (single battery source, no duplicated BAT row); slim
service strip with the mascot; peek-rail apps with a segmented
16-position bar (replaces dots + counter). Banner state compresses
card/strip/rail so nothing reaches the softkey divider.

**Home alt (screen 38):** list-first concept — compact hero line +
app list (rail and drawer merged). Pick 02 or 38. (Neither shipped — H3/S4 below won.)

**Boot (screen 01, primary):** enlarged filled mascot emblem
(continuity with the Home strip bot), antenna beacon, tracked
wordmark, segmented bar + % below, FW/SoC corner stamps, skip hint
on its own line. **Boot alt (screen 39):** minimal — small emblem,
hairline progress, quiet %. Pick 01 or 39.

## Primary home & boot (H3 + S4, chosen)

Branding: no `LAVA A3` / `CUSTOM OS` labels on device screens.
`Kōzō OS` appears only on boot and About; maker `armevox` is
credited on About and in the boot-log footer. Status bar carries
no wordmark (battery % only, right-aligned).


**Home = H3 giant-date (screen 02, also 42):** no apps anywhere.
Top row: time `19:07` bold + muted `:32` seconds, battery **segment
bar only** at right (no duplicate % — the status bar already shows
it). Giant day numeral (`08`, 34px) with DECEMBER / 2026 / TUESDAY
stacked beside it, rule, then TRACK/TIMER/TORCH label-value rows
with hairlines (TIMER lights accent2 when counting, TORCH lights
ok when on). Centre softkey **APPS** opens the drawer, right MORE
opens quick sheet; layout shifts down 12px under banner, rows end clear
of the divider; no instructional prompt text anywhere. Firmware: `draw_home`
rewrite only; `_font(34)` maps to a scaled FONT_HERO digit pair or
FONT_BODY at 2x — decide at implementation time.

**Boot = S4 boot-log (screen 01, also 53):** `BOOT` tracked heading
+ rule; BIOS/MEMORY/DISPLAY/STORAGE/UI rows with dotted leaders to
right-aligned values (OK in accent2, 90% fg); segmented progress
hairline + block cursor; skip hint bottom-left. No mascot, no
emblem. Boot alt (39) remains as the minimal fallback.

All other v7 concepts remain in the gallery for reference; H3/S4
are the primaries unless superseded.

## New apps v8 spec (12-hour default)

**Clock format:** 12-hour is the default everywhere (Home `7:07 :32 PM`,
Lock, dual-time SECOND card shows `7:07 AM`). Firmware: 
`SYS_CFG_FLAG_24H` clear in factory defaults; Settings > Clock >
24H Clock remains an opt-in toggle. Durations (stopwatch/countdown/
pomodoro) stay mm:ss.

**Alarm (55/56):** alarm cards (time, label, repeat days, ON/OFF
pill); editor with hero time + AM/PM pill, label, weekday chips,
enable pill. Behaviour spec: fires from any state incl. DIMMED/
SLEEP (wake + sound + vibe + full-screen ring screen, snooze 9 min
on OK, dismiss on END-hold); next-alarm shown in Home TIMER row.
(Firmware shipped a 10-minute snooze and does not show next-alarm
on Home — see divergences.)
Persistence: cfg_slot-style A/B record on SD `/ALARMS.TXT` (plain
lines `HHMM DAYS LABEL ON`) until NOR writes are proven.

**2FA Authenticator (57/58/59):** TOTP list (issuer/account, code,
remaining-time bar), detail (hero code, masked secret), and
**.txt import**: one `ISSUER ACCOUNT BASE32SECRET` per line (e.g.
`GITHUB ARMEVOX JBSWY3DPEHPK3PXP`), bad lines skipped+counted.
Needs: HMAC-SHA1 in services, accurate RTC (codes drift with RTC
error - show drift warning if RTC unset), secrets stored in
`/AUTH.DB` on SD in this spec (plaintext warning in About; PIN lock
is a follow-up). COPY puts the code on the USB log. (Firmware
shipped `/AUTH.TXT` storage with masked detail display and no
on-device warning/PIN yet; COPY toasts the code — see divergences.)

**Pomodoro (60):** FOCUS pill, hero remaining, session segments,
next-break line, done/streak counters. Reuses the countdown
service: Home TIMER row shows remaining work/break; completion
beeps + strip flash. 25/5 default, long break 15 after 4.

**More ideas (prioritised):** Notes (reuse Reader+T9) · World Clock
(H9 as an app) · Battery History graph · Files Copy/Move/Mkdir ·
Habit Tracker · QR display from .txt · FM Radio (blocked on
`fmprobe` HW verdict).

## Typography & spacing system (v3)

One rhythm and one type scale across every screen (mock weights map to
firmware size/colour/tracking — firmware fonts are single-weight):

| Role | Mock | Firmware | Use |
|---|---|---|---|
| Display | Hero bold | FONT_HERO | Clock, timers, lock, calc result |
| Title | Body bold | FONT_BODY accent/fg | Screen & card titles, focused labels |
| Body | Body regular | FONT_BODY | Row labels/values/filenames unfocused |
| Label | Micro bold, tracked +1.5, + rule | FONT_MICRO tracked | Section tags |
| Caption | Micro regular muted | FONT_MICRO muted | Dates, counts, hints, telemetry labels |

Spacing rules: screen margin 4 (cards 120 wide); **list pitch 18,
row height 17 everywhere** (Settings shows 6 rows); hairline
separators under unfocused rows; dim rule under section tags; values
right-aligned to one column (x=118); softkey labels tracked +1;
header cards 16 high at y=16; viewport 14–144, softkeys 146–159.
This replaces the previous ad-hoc 17/18/19/20 pitches per screen.
(Firmware kept 20 px for Settings/Launcher — see divergences.)

**Alignment grid (v3.1):** outer margin x=4..124 for all cards/rows;
list text column x=8; card-padded text x=12 (headers, sheet titles,
now-playing card); list value right-edge x=118; card-padded value
right-edge x=116; bars end x=120 (card inner padding) or 118 in
sheets; hairlines and tag rules span x=8..118; scrollbars occupy
x=121..124 (flush with card edge); softkey slots 4/45/86 w=38;
peek-rail tiles inside the margin (4..30 / 34..94 / 98..124).
Every screen is drawn against this grid — no per-screen offsets.

## Theme variants (20)

All rendered on Home/Lock/Settings/Files (`out/variants/`, gallery page
`variants.html`, contact sheet `out/variants/contact_sheet.png`).
Tokens can be mixed across themes; the winner becomes the firmware
default `ui_theme_t` entry. FW = exact stock `ui_core.c` RGB565 tokens
(`surface2` shown = firmware `rim`, `dim` = firmware `border`).

| # | Name | Character |
|---|---|---|
| A | Midnight Electric | Proposal-era default candidate — ice-blue on deep navy (firmware default is Mono Ice, L) |
| B | Royal Cobalt | Indigo-royal, softer periwinkle |
| C | Abyss | Teal-navy, cyan accent + mint telemetry |
| D | Ultraviolet | Blue-violet neon focus |
| E | Steel Slate | Desaturated slate, quietest |
| F | Navy & Amber | Navy canvas, amber accent, blue telemetry |
| FW | Obsidian Amber (firmware) | Former firmware default, now index 1: black, amber accent, cyan accent2 |
| FW | Flipper Classic (firmware) | Stock: orange canvas, near-black green ink |
| FW | Pocket Paper (firmware) | Stock: cream paper, deep-blue ink |
| FW | CRT Phosphor (firmware) | Stock: phosphor green on black |
| G | Arctic Ice | Light ice-blue paper, navy ink |
| H | Crimson Noir | Coral-red on near-black red-brown |
| I | Solar Ember | Hot orange on scorched brown-black |
| J | Forest | Vivid green on deep woods |
| K | Sakura Dusk | Pink on plum-black |
| L | Mono Ice | Silver-blue monochrome, pale accent |
| M | Gold Noir | Canary gold on black-olive |
| N | Synthwave | Neon magenta/violet + cyan |
| O | Desert Sand | Light warm sand, terracotta accent |
| P | Blueprint | Drafting blue, white lines/focus |

## Screen inventory (37 renders in `out/`)

01 boot · 02 home peek · 03 home+countdown · 04 home low-bat+toast ·
05 launcher · 06 lock · 07 off-charge · 08 settings/display ·
09 settings/sound · 10 settings/diagnostics (new) · 11 files ·
12 files sheet · 13 hex · 14 reader list · 15 reader text · 16 music ·
17 photos grid · 18 image viewer · 19 signal · 20 stopwatch ·
21 calculator · 22 countdown · 23 calendar · 24 monitor · 25 input lab ·
26 torch tools · 27 snake · 28 simon · 29 about · 30 controls (new) ·
31 text entry · 32 quick sheet · 33 power menu · 34 confirm modal ·
35 files marquee (v2) · 36 volume OSD (v2) · 37 theme switcher

## Decision checklist (historical — resolved in implementation, see divergences)

1. Home peek rail: keep, or prefer previous 3-tile rail? (Resolved: neither — H3 shipped.)
2. Hero clock size on Home vs telemetry density (BAT bar/SD/AUX)?
3. Toggle pills (filled vs outline) — clear enough at native size?
4. Filename budget: 12 chars + `~` at 9px, or smaller font for more chars?
5. Settings diagnostics subscene: worth the extra navigation level?
6. Theme default is Mono Ice (L); switcher layout (screen 37) approved?
7. Any screen to drop/merge (e.g. viewers under Files)?
8. Motion durations acceptable before prototyping exits in firmware?

## Theme switcher (final design, screen 37)

Replaces blind LEFT/RIGHT cycling through names:

- **Entry:** Settings › Theme (value shows current theme name; OK opens switcher).
- **List:** all 20 themes, grouped order = Mono Ice first (default), then
  Midnight/Royal/Abyss/Ultraviolet/Steel/Navy&Amber, stock FW themes, experiments.
  Each row: name + 4 swatches (bg / surface / accent / accent2) drawn in that
  theme's own colours. Current theme marked with a filled square.
- **Live preview:** cursor movement immediately re-themes the whole UI
  (`ui_theme_set(candidate)` + remount) — what you see is what you apply.
  Preview strip names the candidate in full.
- **APPLY (centre softkey / OK):** writes `cfg->theme_idx`, saves, pops back.
- **CANCEL (RSK / END):** restores the pre-entry theme, pops back (no save).
- Scrollbar + `n/20` in header; rows glide with the existing pill motion.

Firmware mapping (as implemented): `SCENE_THEME` in `ui_shell.c`
(draw/key/enter cases + softkey labels), `SR_THEME` becomes RK_NAV,
`settings_value` reads `ui_themes[cfg->theme_idx].name`,
`UI_THEME_COUNT` 4→20 in `ui_core.h`, clamps in `ui_power.c`/`apply_cfg`
updated from 3 to `UI_THEME_COUNT-1`, Mono Ice at index 0 (matches
`ui_cfg_defaults` theme_idx=0, so factory default is Mono Ice).
Simulator keeps legacy per-theme shot filenames (flipper/paper/
phosphor) plus `11b_theme_switcher` — read simulator shots by
content, not filename.

## Firmware implementation plan (completed — record of how it landed)

All phases landed in firmware by 2026-12-14; see divergences above
for where reality differed from this plan (pitches, slide-outs).

1. **P1 tokens/icons:** theme table → 20 entries (Mono Ice index 0, default),
   contrast-lifted muted per theme, redrawn 16px icons, truncation helper.
2. **P2 shell screens:** Home peek rail + hero clock, Settings value
   column/pills + Diagnostics subscene, Files glyph rows, lock polish,
   `SCENE_THEME` switcher above.
3. **P3 motion:** overlay slide-outs, key-frame immediacy, Home entrance
   cold-boot only, mascot strip, marquee focused filenames, OSD card.
4. **Verify per phase:** `make -C simulator clean run` (update counted-tap
   scenarios + theme indices), `make -C firmware` + layer check, HW smoke
   on both panels (ST7735S/GC9106 contrast differs, esp. Mono Ice pale
   accent), re-measure UI task HWM (SVC margin is at its assert floor).
