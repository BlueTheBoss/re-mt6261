# Design language — Lava A3 UI (128×160 RGB565)

Source of truth for the shipped UI (`services/ui_homescreen.c`,
`services/ui_kit.c`, `services/ui_app.c`, `services/ui_neobrutal.c`).
Updated for UI cleanup stages 1–4 + app deletion (`0b0136c`):
homescreen + empty drawer shell only; all app pages deleted; deck
cards visual-only (OK/digits open the drawer); theme cycling has no
UI entry point.

## Canvas & grid

- Panel: **128 × 160 px**, RGB565, portrait.
- Macro-grid: **8 px** (16 × 20 tiles); micro-spacing **4 px**.
  All layout is integer pixels; **no floating point anywhere**.
- Safe margins: content starts at `x=4`, cards end at `x=124`.
- Rendering is **immediate-mode PIO** (no framebuffer): full-screen
  redraws cost tens of ms. Redraws must be dirty-region based;
  periodic refresh budget ≤ ~50 ms per tick.

## Color tokens (RGB565)

Three runtime themes (`ui_theme_t` in `ui_theme.h`).
`ui_theme_cycle()`/`ui_theme_set()` remain in `ui_neobrutal.c` but
have **no UI entry point** (SETUP page deleted); boot default is
CYBER. The LSK theme-cycle fallback in `ui_homescreen.c` is
unreachable under shipped HAL wiring (`open_drawer` set):

| Token | CYBER (default) | PAPER | DMG |
|---|---|---|---|
| `bg` (canvas) | `#181818` | `#F4F1EA` | `#9BBC0F` |
| `surface` (cards) | `#262B33` | `#FFFFFF` | `#8BAC0F` |
| `accent` (focus) | `#FF8200` | `#B8FF00` | `#0F380F` |
| `accent2` (secondary) | `#00E5FF` | `#E63A36` | `#306230` |
| `ink` (borders/shadow) | `#000000` | `#111111` | `#0F380F` |
| `text` | `#F4F1EA` | `#111111` | `#0F380F` |
| `text_inv` (on accent) | `#111111` | `#111111` | `#9BBC0F` |
| `bar_bg` | `#0A0A0A` | `#111111` | `#0F380F` |
| `bar_text` | `#FF8200` | `#B8FF00` | `#9BBC0F` |

Color conversion: `RGB565 = ((r>>3)<<11) | ((g>>2)<<5) | (b>>3)`
(`HTML2COLOR` in `gfx.h`).

## Typography

- Built-in 5×7 1-bit font, **6 px advance / char at scale 1**,
  7 px line height (9–11 px pitch in homescreen telemetry/value boxes).
- `font_pixel_sm` = scale 1 — labels, cards, softkeys, menus.
- `font_pixel_lg` = scale 2 — clock (`HH:MM`, ~60 px wide).
- All-caps labels; values right-aligned in fixed columns
  (homescreen telemetry x94 w24, `paint_tel_value`).

## Components

- **Card**: flat fill + **2 px solid ink border** (double-drawn
  1 px boxes) + `(+2,+2)` hard drop shadow in ink. Corner radius 0.
  Shadows paint exposed SE strips only; faces fill interior only.
- **Button**: card style; focused = `accent` fill + `text_inv` text.
  Pressed state shifts fill `(+2,+2)` covering the shadow
  (tactile press-into-shadow); only the vacated NW L-strips are
  cleared to `bg`.
- **Status bar** (top, 16 px): `bar_bg` fill, 2 px ink rule at y=14.
  Left: brand `LAVA A3`. Right: battery outline (18×9) + nub +
  0–4 segment fill. (SD/AUX state lives in the clock-hero telemetry
  column, not the bar.) Steady-state updates repaint only the
  battery interior rect.
- **App deck**: 3 visible cards (fp 38×42, 3 px gap, hard-cut
  window) over 5 visual-only deck entries (MUSIC/FILES/CAM/DIAG/
  SETUP labels+icons remain; none launches a page — OK/digits open
  the empty drawer); focused card uses accent + corner brackets;
  position dots at y135; 16×16 icon, label below.
- **Softkey bar**: three buttons (APPS / OPEN / TORCH on home) at y=138, h=20.
  Drawer shows BACK/blank/blank. No other screens exist.
- **Toast**: accent card (96×18) near top, single-step, expires
  after 2.1 s; expiry repaints only the widgets underneath.
- **Now-playing strip**: state icon (PLAY/PAUSE/STOP-ghost), track
  title, 8-band mini spectrum (attack instant, release 1 px/tick,
  peak-hold dots), 18-segment progress (delta-painted). Rendered only —
  `hal_playing()` is always false and `hal_get_track()` always
  returns NO TRACK/0%/static bands, so it never plays.

Layout map (homescreen): status bar y0–15 · clock hero (4,20,120×38,
divider x72, telemetry BAT/SD/AUX column) · now-playing (4,62,120×26) ·
deck (y92, h42) · dots y135 · softkeys (y138, h20). The drawer
uses the unified frame: status bar · header card (4,18,120×18)
'APPS' · body y38–137 ('NO APPS') · softkeys y138. No leaf pages.

## Iconography

- 16×16 1-bit sprites, MSB-first rows, 32 B each, `const` in
  `.rodata` (XIP NOR flash, **0 B RAM**): MUSIC, FILES, CAM,
  DIAG, SETUP (see `ui_icons.h`); rendered as horizontal runs.
- 8×8 micro icons: PLAY (triangle), PAUSE (bars), STOP (hollow
  square = idle/no-track ghost state).
- Icons render in the current text color (fg per state).

## Interaction rules

- **Deck navigation**: LEFT/RIGHT cycle apps (wrap-around);
  digits 1–5 select + open the (empty) drawer immediately (press).
  UP/DOWN open the drawer.
- **OK**: press = button shift (visual), **release = open drawer**.
- **LSK**: open app drawer (APPS). Theme selection is on the
  SETUP page — deleted; no theme-selection UI exists now (§Color tokens).
- **RSK / torch switch**: toggle torch + toast `[TORCH: ON/OFF]`
  (fires on release; torch state read from `torch_get()`).
- **Drawer** (empty shell): APPS header + NO APPS + BACK softkey;
  END press or LSK release → home; all other keys no-op.
- **Pages**: none. Navigation is HOME ↔ DRAWER only; END on the
  homescreen is ignored. Unmapped keys are ignored everywhere.
- Homescreen actions give immediate feedback (shift, toast, or
  screen change); in the empty drawer, other keys are silent
  no-ops by design.

## Data bindings (HAL hooks)

Battery % from VBAT mV (3400→0 %, 4200→100 %); SD/AUX fields from
FS mount state / headset-detect GPIO; clock from RTC BCD registers
with uptime fallback pre-RTC-init. Torch = GPIO1 (single source:
`torch_get()`), HW-verified. No pages bind to probes anymore;
deleted-page functions survive only as USB-console/HAL paths:
SD `sd` cmd, AUXADC `v`, peek/poke `p`/`w`, camera `cam9`, I2C
`scan` (`main.c`). `hal/fm.c`/`hal/btif.c` remain linked with no
UI caller (future bring-up).

## Performance notes (why dirty regions exist)

PIO pushes pace at 24 GPT4 ticks/byte (ST7735S) ≈ 1.84 µs/px;
a full 128×160 repaint costs ~38 ms, so sent-pixel count is the
budget. Rules (UI cleanup stages 1–3):

- Chrome on screen entry only; steady-state = value boxes / rows /
  slots whose cached content actually changed (idle tick: 0 px).
  Steady-state drawer updates: battery interior only.
- Single LCD writer: UI-task tick (50 ms loop, decimated 125 ms
  homescreen sampling decimated to 125 ms in
  `ui_homescreen_tick`; drawer battery repainted only on segment
  change) or superloop (`ui_app_tick` every iteration).
  The BAT task never draws.
- Batched fills/string writes (no per-pixel windows); icons as
  horizontal runs; shadows as exposed strips.
- Task stacks sized from measured watermarks (`tasks` command):
  HB 56w / BAT 64w / UI 224w (peak 131w) / USB 256w (peak 172w).
  Undersizing either UI or USB stack wedges the scheduler via the
  switch-away canary — keep >40% margin over measured peaks.
