# Design language — Lava A3 UI (128×160 RGB565)

Source of truth for the shipped UI (`services/ui_homescreen.c`,
`services/ui_kit.c`, `services/ui_app.c`, `services/ui_neobrutal.c`).
Updated for the UI cleanup (stages 1–4, 2026-12-08): homescreen +
app drawer navigation, per-widget dirty repaint, single-writer tick.

## Canvas & grid

- Panel: **128 × 160 px**, RGB565, portrait.
- Macro-grid: **8 px** (16 × 20 tiles); micro-spacing **4 px**.
  All layout is integer pixels; **no floating point anywhere**.
- Safe margins: content starts at `x=4`, cards end at `x=124`.
- Rendering is **immediate-mode PIO** (no framebuffer): full-screen
  redraws cost tens of ms. Redraws must be dirty-region based;
  periodic refresh budget ≤ ~50 ms per tick.

## Color tokens (RGB565)

Three runtime themes (`ui_theme_t` in `ui_theme.h`), selected on the
SETUP page (THEME row); a cycle repaints the current screen once:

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
  7 px line height (9–11 px pitch in value/list pages).
- `font_pixel_sm` = scale 1 — labels, cards, softkeys, menus.
- `font_pixel_lg` = scale 2 — clock (`HH:MM`, ~60 px wide).
- All-caps labels; values right-aligned in fixed columns (kit value
  box x64 w56; list value x88 w32).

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
  window) over 5 apps; focused card uses accent + corner brackets;
  position dots at y135; 16×16 icon, label below.
- **Softkey bar**: three buttons (APPS / OPEN / TORCH on home;
  per-page labels elsewhere) at y=138, h=20.
- **Toast**: accent card (96×18) near top, single-step, expires
  after 2.1 s; expiry repaints only the widgets underneath.
- **Now-playing strip**: state icon (PLAY/PAUSE/STOP-ghost), track
  title, 8-band mini spectrum (attack instant, release 1 px/tick,
  peak-hold dots), 18-segment progress (delta-painted).

Layout map (homescreen): status bar y0–15 · clock hero (4,20,120×38,
divider x72, telemetry BAT/SD/AUX column) · now-playing (4,62,120×26) ·
deck (y92, h42) · dots y135 · softkeys (y138, h20). Drawer/pages use
the unified frame: status bar · header card (4,18,120×18) · body
y38–137 · softkeys y138.

## Iconography

- 16×16 1-bit sprites, MSB-first rows, 32 B each, `const` in
  `.rodata` (XIP NOR flash, **0 B RAM**): MUSIC, FILES, CAM,
  DIAG, SETUP (see `ui_icons.h`); rendered as horizontal runs.
- 8×8 micro icons: PLAY (triangle), PAUSE (bars), STOP (hollow
  square = idle/no-track ghost state).
- Icons render in the current text color (fg per state).

## Interaction rules

- **Deck navigation**: LEFT/RIGHT cycle apps (wrap-around);
  digits 1–5 select + launch immediately. UP/DOWN open the drawer.
- **OK**: press = button shift (visual), **release = launch**.
- **LSK**: open app drawer (APPS). Theme selection is on the
  SETUP page.
- **RSK / torch switch**: toggle torch + toast `[TORCH: ON/OFF]`
  (fires on release; torch state read from `torch_get()`).
- **Drawer**: UP/DOWN/LEFT/RIGHT move (LEFT/RIGHT jump a window),
  digits 1–8 select + launch, OK release launches, LSK/END = back home.
- **Pages**: cursor on press, OK/LSK on release (matched key),
  END pops exactly one level (page → drawer → home; FILE HEAD →
  file list first). Unmapped keys are ignored.
- Every key action gives immediate visual feedback (shift, toast,
  or screen change) — no silent states.

## Data bindings (HAL hooks)

Battery % from VBAT mV (3400→0 %, 4200→100 %); SD/AUX fields from
FS mount state / headset-detect GPIO; clock from RTC BCD registers
with uptime fallback pre-RTC-init. Torch = GPIO1 (single source:
`torch_get()`), HW-verified. Pages bind to: SD file list/head-dump,
register peek list, AUXADC channels, HCI reset probe, camera
SCCB probe, FM init + tone generators.

## Performance notes (why dirty regions exist)

PIO pushes pace at 24 GPT4 ticks/byte (ST7735S) ≈ 1.84 µs/px;
a full 128×160 repaint costs ~38 ms, so sent-pixel count is the
budget. Rules (UI cleanup stages 1–3):

- Chrome on screen entry only; steady-state = value boxes / rows /
  slots whose cached content actually changed (idle tick: 0 px).
- Single LCD writer: UI-task tick (50 ms loop, decimated 125 ms
  homescreen sampling, 500 ms live-page values) or superloop.
  The BAT task never draws.
- Batched fills/string writes (no per-pixel windows); icons as
  horizontal runs; shadows as exposed strips.
