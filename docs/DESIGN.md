# Design language — Lava A3 UI (128×160 RGB565)

Extracted from the shipped firmware UI (`firmware/main.c` test UI +
neubrutalist homescreen) and the design spec that drove it.
This document is the source of truth when rebuilding the UI on the
µGFX-compatible layer (`services/gfx.h`, `services/gdisp.c`).

## Canvas & grid

- Panel: **128 × 160 px**, RGB565, portrait.
- Macro-grid: **8 px** (16 × 20 tiles); micro-spacing **4 px**.
  All layout is integer pixels; **no floating point anywhere**.
- Safe margins: content starts at `x=4`, cards end at `x=124`.
- Rendering is **immediate-mode PIO** (no framebuffer): full-screen
  redraws cost tens of ms. Redraws must be dirty-region based;
  periodic refresh budget ≤ ~50 ms per tick.

## Color tokens (RGB565)

Three runtime themes (`ui_theme_t` in `ui_theme.h`), cycled by LSK:

| Token | CYBER (default) | PAPER | DMG |
|---|---|---|---|
| `bg` (canvas) | `#111111` | `#F4F1EA` | `#9BBC0F` |
| `surface` (cards) | `#1E1E1E` | `#FFFFFF` | `#8BAC0F` |
| `accent` (focus) | `#FF8200` | `#B8FF00` | `#306230` |
| `accent2` (secondary) | `#00E5FF` | `#FF5E5B` | `#306230` |
| `ink` (borders/shadow) | `#000000` | `#111111` | `#0F380F` |
| `text` | `#F4F1EA` | `#111111` | `#0F380F` |
| `text_inv` (on accent) | `#111111` | `#111111` | `#9BBC0F` |
| `bar_bg` | `#080808` | `#111111` | `#0F380F` |
| `bar_text` | `#FF8200` | `#B8FF00` | `#9BBC0F` |

Color conversion: `RGB565 = ((r>>3)<<11) | ((g>>2)<<5) | (b>>3)`
(`HTML2COLOR` in `gfx.h`).

## Typography

- Built-in 5×7 1-bit font, **6 px advance / char at scale 1**,
  7 px line height (10 px line pitch in lists).
- `font_pixel_sm` = scale 1 — labels, cards, softkeys, menus.
- `font_pixel_lg` = scale 2 — clock (`HH:MM`, ~60 px wide).
- All-caps labels; values right-aligned in a fixed column (x=58)
  on diag-style rows.

## Components

- **Card**: flat fill + **2 px solid ink border** (double-drawn
  1 px boxes) + `(+2,+2)` hard drop shadow in ink. Corner radius 0.
- **Button**: card style; focused = `accent` fill + `text_inv` text.
  Pressed state shifts fill `(+2,+2)` covering the shadow
  (tactile press-into-shadow). Bounding box cleared to `bg` first.
- **Status bar** (top, 16 px): `bar_bg` fill, 2 px ink rule at y=14.
  Left: `SD` badge (accent, when mounted), `AUX` badge (accent2,
  when headset in). Center: clock text in `bar_text`. Right:
  battery outline (18×9) + nub + 0–4 segment fill.
- **App deck**: 3 visible cards (38×44, 3 px gap) sliding over
  5 apps; focused card uses accent; focus corner-pixel marker;
  16×16 icon top, label bottom.
- **Softkey bar**: three buttons (THEME / OPEN / TORCH) at y=140.
- **Toast**: accent card (96×18) centered near top, auto-expires
  after ~3 periodic ticks.
- **Now-playing strip**: pause/play 8×8 icon, track title,
  8-band mini spectrum (segment heights 1–8), segmented progress.

Layout map (homescreen): status bar y0–16 · clock card (4,20,72×38) ·
telemetry card (80,20,44×38) · now-playing (4,62,120×26) ·
deck (y92–136) · softkeys (y140–159).

## Iconography

- 16×16 1-bit sprites, MSB-first rows, 32 B each, `const` in
  `.rodata` (XIP NOR flash, **0 B RAM**): MUSIC, FILES, CAM,
  NOTES, SETUP (see `ui_icons.h`).
- 8×8 micro icons: PLAY (triangle), PAUSE (bars).
- Icons render in the current text color (fg per state).

## Interaction rules

- **Deck navigation**: LEFT/RIGHT cycle apps (wrap-around);
  digits 1–5 select + launch immediately.
- **OK**: press = button shift (visual), **release = launch**.
- **LSK**: cycle theme + toast with theme name.
- **RSK / torch switch**: toggle torch + toast `[TORCH: ON/OFF]`.
- **UP/DOWN** on homescreen: audio toggle affordance (stub until
  playback path exists).
- **Back**: END/LEFT from any sub-page returns to menu/home.
- Every key action gives immediate visual feedback (shift, toast,
  or screen change) — no silent states.

## Data bindings (HAL hooks)

Battery % from VBAT mV (3400→0 %, 4200→100 %); SD badge from FS
mount state; AUX badge from headset-detect GPIO; clock from RTC
(TODO: wall-clock regs; currently uptime-derived). Torch = GPIO1
(HW-verified). Test pages bind to: SD file list/head-dump,
register peek list, AUXADC channels, HCI reset probe, camera
SCCB probe, FM init + tone generators.

## Performance notes (why dirty regions exist)

PIO pixel pushes are ~0.85 µs/byte-pair paced; a full 128×160
repaint costs ~40 ms. Rules:
- Repaint only dirty regions (status/clock/now-playing tick at
  500 ms; deck/softkeys on change only).
- 1-bpp icons drawn as 1 px fills — static screens only.
- Live pages (registers/sensors/diag) redraw on the 500 ms
  heartbeat tick, never per-loop-iteration.
