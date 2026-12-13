# Design — Lava A3 hybrid UI (128×160 RGB565)

**Old design language, new engine and features.** Visuals follow the
retired neobrutalist homescreen/drawer (`ui_homescreen`, `ui_kit`,
`ui_neobrutal`, `ui_theme` — deleted files, geometry/token reference
only via git history); underneath sits the spec UI implemented
2026-12-08 from the master spec
(`lava_a3_custom_os_premium_ui_system_agent_spec.md` §§1–9):
scene stack, Settings tree, Files/Hex, Signal, Stopwatch, About,
Text/T9, Quick Sheet, Power Menu, lock/power states, battery gauge.

Status (2026-12-09): **HW-verified working** — the user flashed and
ran it; slow-UI freeze fixed (UI task stack 224→384w, diff-suppressed
flush, audio init caching). Premium motion (boot splash, glides,
press physics), smooth sequenced screen on/off + single-owner KPLED,
and 7 new apps + 2 games (Calculator, Countdown, Calendar, Reader,
Monitor, Input Lab, Torch Tools, Snake, Simon — see
§Apps below) landed the same day. Builds + 90-shot PC
simulator verified.

## Files (all in `firmware/services/` unless noted)

| File | Role |
|---|---|
| `ui_core.h/.c` | Renderer: PSRAM backbuffer (40,960 B) + snapshot + on-screen mirror in `.psram_bss`, dirty-rect coalescer (max 4, >65% collapses), **diff-suppressed flush** (`ui_flush_dirty_diff`: unchanged frames cost zero bus time; changed frames push only differing row runs in 32-row yielding bands), clip stack (depth 4), view offset for transitions, 4 themes (old tokens `ink/bar_bg/bar_text/accent2` added), MICRO/BODY/HERO fonts, neobrutalist primitives (`ui_draw_card_nb`, `ui_draw_card_elev`, `ui_draw_button_nb`, `ui_fill_string_box`, `ui_draw_box_border`), chamfer/Bayer/2-bit-AA primitives, gamma backlight fade, FB audio/haptic sequencer, **motion core** (ease-out/inout/spring Q8 curves, `ui_glide_t` pill glide 80 ms ease-out, `ui_press_step` press physics, boot timing API, progress/segment bars) |
| `ui_input.h/.c` | Key FSM (PRESS/REPEAT/LONG/RELEASE, spec 4.1 timings, 12 s stuck guard, 16-slot ring) + multi-tap T9 engine with symbol picker |
| `ui_power.h/.c` | Battery gauge (2 s samples, EMA `(7f+r)/8`, −120 mV charge offset, OCV LUT 3400–4180 mV, directional hysteresis), ACTIVE/DIMMED/SLEEP timeouts, **sequenced panel sleep/wake** (fade completes before `0x28`; `0x29` then fade-up; idempotent in `hal/lcd.c`), first-click wake/swallow law, lock flag, clean shutdown, safe mode, A/B CRC `sys_cfg_t`, **KPLED single owner** (`ui_set_kpd_led_mode` AUTO/ON/OFF; AUTO = ACTIVE + 3 s activity hold; OFF in DIMMED/SLEEP in AUTO) |
| `ui_shell.c` + `ui_app.h` | Scene stack (max 8, 140 ms slides with incoming-strip masking), chrome (brand status bar / 130 px viewport / button softkeys), screens, overlays (bottom toast, banner, OSD, modals, quick sheet, power menu), background services (torch/stopwatch strip), boot splash (~1.1 s, skippable), USB screenshot (yielding), panic screen. Keeps the `ui_app_init/tick/on_kpd` glue `main.c` calls |

Rules honored in all four files: zero `float`/`double`, zero
`malloc`/`free`, zero `delay_ms()` in UI paths (grep-verified), idle
draw rate 0 FPS (redraw only on state/animation change; unchanged
recompositions skip the LCD bus entirely via the diff flush).

## Look & motion (final hybrid)

- **Status bar:** `LAVA A3` wordmark + battery icon only (R-02
  invariant); readout optional left of icon. Rim highlight row at
  y=14 under the ink line.
- **Home:** clock card (BODY clock in old box, date, divider,
  `BAT/SD/AUX` telemetry), service strip (`NO TRACK` / `TMR` /
  `TORCH ON` + spectrum + segmented progress), app-deck tiles
  (38×42, corner brackets, press shift, FILES ghost, position
  dots). LEFT/RIGHT glide focus (wrap snaps), digits select+launch,
  OK launches **on release**, LSK opens drawer, RSK toggles torch.
- **Drawer:** accent `APPS` header bar + list rows (5 visible,
  gliding pill). List-only (grid mode removed).
- **Softkeys:** 38×20 neo-brutal buttons at y138; empty label =
  no pill (plain strip). Pressed follows held key; TORCH focused
  while torch on (not while locked).
- **Boot:** emblem (fade lut stages + spring settle), wordmark,
  segmented progress, HERO percent; any key skips (held-key poll);
  keys are gated behind the splash. Anim OFF → straight home;
  REDUCED → 550 ms.
- **Motion:** scene slides 140 ms (incoming strip bg-masked),
  list/deck/settings pills glide 80 ms ease-out, modal/sheet
  entrances slide +8 px, toast slides up at bottom (y124),
  banner slides, deck press shifts 0–2 px via `ui_press_step`.
  Close animations for modals/banner/toast are snap+remount
  (known gap, see deviations).
- **Power visuals:** DIMMED fades to level 1, SLEEP fades to 0
  then panel off after 320 ms, wake = panel on + 160 ms fade-up.
  Critical strip retitles to `CHARGING`/`CHARGED - FULL` (ok
  color) while on charger. Battery segments round (`(pct*4+50)/100`,
  min 1).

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
  SVC stack assert margin is **exactly 1024 B** — see Deviations.
- **Endianness**: `lcd_push_pixels()` sends native RGB565 hi-byte
  first, so `UI_LCD_BIG_ENDIAN` defaults to 0 and theme tokens are
  stored native.
- **Backlight**: gamma LUT (0–10 → duty 0–255) maps to the 3-bit
  ISINK steps with ceil-to-step-1, so DIMMED (user level 1) is
  visible instead of rounding to off.
- **Panel sleep**: `0x28/0x29` sequenced with fades only. SLPIN
  (0x10)/SLPOUT (~120 ms) deferred — no proven sender exists in
  `hal/lcd.c`; needs HW timing proof on both panels.
- **KPLED ownership**: `ui_power` is the sole writer in FLASH
  builds (heartbeat toggling removed; `kernel/tasks.c` fault
  strobes still write it — corruption paths only). RAM diag
  builds keep the strobe (no `ui_power` linked there).
- **Fonts**: MICRO/BODY are the 5×7 table (BODY = 6×9 synthesis);
  punctuation past `Z` was authored after simulator screenshots
  showed `?` glyphs. `[`/`]` render like parens at 5×7, so UI
  strings avoid brackets (`ON`/`OFF`, `BIN`, `OPTS`, `SEL`).
  Lowercase folds to uppercase in MICRO/BODY (T9 badges read
  `LOW/CAP1/CAP/123` semantics via glyphs only — see Deviations).
- **HAL key enum renamed** `KEY_*` → `KPD_KEY_*`
  (`hal/keypad.h/.c`, `main.c`) so it can coexist with `ui_core.h`'s
  `ui_key_t` enumerators in one translation unit.

## Known deviations / not-yet-possible

- **Settings persistence is RAM-only**: `sys_cfg_t` A/B slot + CRC
  logic is complete (host-tested via `make -C firmware test-cfg`), but
  the SFI write driver sits behind `NOR_WRITE_ENABLE` (default 0,
  HW-unproven), so `sys_cfg_save()` fails honestly and the UI toasts
  `NOT SAVED (NOR RO)`. Settings reset on reboot for now.
- **SVC stack margin is exactly 1024 B** (assert minimum):
  re-measure the UI task high-water mark on hardware (`tasks`
  console) after the 384w bump; trim or PSRAM-move statics before
  adding more SRAM state.
- **Exit animations snap**: modals/sheet/quick/power close and
  banner/toast expiry repaint via remount (correct, not animated).
  Overlay dimming uses Bayer 2×2 only (no 4×4 gradient dither).
- **SD writes are limited**: Files browses subdirectories, Hex pages
  whole files, Reader slides 4 KiB windows; the sheet's Delete,
  Rename and Save Log write via CMD24 + FAT/dirent updates, and
  Settings Format SD rebuilds the FAT32 volume (all behind confirms;
  HW verdict pending). No copy/mkdir yet. Screenshot still streams
  BMP over USB CDC.
- **USB mode** is CDC-only in this firmware (Mass Storage row
  toasts and stays CDC); stock composite CDC+MSC is not reproduced.
- **Vibration**: FB vibe slots toggle the PMU VIBR LDO rail, but no
  motor is populated on this unit (STOCK_RE P5) — no felt effect.
- **Audio**: FB tones use `audio_beep` with cached amp init
  (CON7 bias re-asserted per beep); there is no PCM playback path
  yet, so the media archetype ships as the Signal (VBAT
  oscilloscope) screen instead of a music player. The service
  strip spectrum is stopwatch-derived, not audio.
- **Charge-done** uses a proxy (`charging && filt ≥ 4150 mV`):
  `mt6261.h` names no PMU charge-done bit.
- **Off-charge screen** renders whenever `ui_power` reports
  `PWR_OFF_CHARGING`/`PWR_NO_POWER_TRICKLE`, but nothing enables
  off-charge mode yet (boot-flow work); no pulse/peek interaction.
- **Last Crash** reads `crash_rec`, which `main.c` copies and
  clears before `ui_app_init`, so it shows `NO CRASH REC` after
  normal boots until `main.c` exposes a getter. `ui_panic_show`
  has no caller yet.
- **Home clock** uses FONT_BODY in the old box (FONT_HERO would
  clip); mascot deck removed with the old `home_deck` modes
  (field retained in `sys_cfg_t` for compatibility, ignored).
- **T9 alpha** folds to uppercase glyphs; the only live prompts
  are numeric time/date.

## PC simulator

`simulator/` (host-only, never linked into firmware) compiles the
real UI sources against stub HALs, drives scripted key/battery/RTC
sequences, and screenshots the panel stub — including frame
sequences for boot, deck/list glides, scene transitions, and the
pressed state: `make -C simulator run` → `simulator/out/*.png`
(90 shots), `contact_sheet.png`, `index.html`. Use it to preview
every screen before flashing.

## Apps (implemented — ex-`NEW_APPS.md` spec, folded 2026-12-13)

Spec was implemented in `firmware/services/ui_shell.c` (scene ids +
`APPS[]` table is the current source of truth; per-app comments carry
`ex-NEW_APPS.md §N` tags). Apps: **Calculator, Countdown, Calendar,
Reader, System Monitor, Input Lab, Torch Tools, Snake, Simon** (+ Music
scene added later). Implementation order was: scene ids/icons/stubs →
Calculator/Calendar/Input Lab → Countdown/Monitor/Torch Tools →
Reader/Snake/Simon → integrate (SVC margin, PSRAM statics) → simulator
shots → HW smoke. Open-at-spec decisions resolved in code: Calculator
clear-all, Countdown softkeys, Input Lab tap point, Simon glyphs.
Historical rendering pipeline notes (pre-gdisp band renderer, SIF pacing
`sif_wait_ticks` 24 ST7735S/10 GC9106, `spd` runtime override) are in git
history (`RENDERING_NOTES.md`, deleted 2026-12-13); current pipeline is
gdisp dirty-region rendering (see Performance notes above).
