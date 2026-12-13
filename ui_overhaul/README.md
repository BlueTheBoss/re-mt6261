# UI Overhaul Proposal — Lava A3 (separate from firmware)

**Status: proposal only. Nothing here is wired into `firmware/`.**
Decision artifact for review: adopt / reject / adjust per screen.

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
python3 ui_overhaul/render.py          # regenerates out/*.png (36 shots)
                                       # + out/contact_sheet.png + index.html
xdg-open ui_overhaul/index.html        # gallery site (before/after + all screens)
# or serve: python3 -m http.server --directory ui_overhaul 8000
```

All mockups are drawn at true device geometry (128×160, rendered ×4).
Typography approximates firmware roles: `F_HERO`→FONT_HERO (digits),
`F_BODY`→FONT_BODY, `F_MICRO/F_SMALL`→FONT_MICRO. Bars/labels that fit
here fit on the panel; hex rows deliberately stay dense-class.

## What's new vs current UI (see gallery "Before/after")

| Area | Change |
|---|---|
| Home | Hero clock (full-width card makes FONT_HERO fit), peek-rail app deck (neighbours crop at edges) replacing sliding 3-tile window, `n/16` counter replacing 16 dots, softkeys `APPS\|OPEN\|MORE` (torch moves to quick sheet, RSK=Back everywhere) |
| Settings | Reserved right-aligned value column (steppers only on focused row, value never moves), toggle pills (filled=ON, outline=OFF), debug rows grouped into new `SYSTEM > DIAGNOSTICS` subscene |
| Files | Type glyphs replace `BIN/DIR` text prefix, 9px row names, `~` truncation preserving extension (`VERYLON~.TXT`), no `0B` for directories, size column never collides |
| Overlays | Sheets/modals designed for symmetric slide-in **and** slide-out (no snap-close); confirm modal keeps Cancel-focused-by-default; power menu Cancel is last/plain |
| Motion rules | Scene 140ms, sheets 120/100ms, pill glide 120ms; Home entrance stagger only on cold boot; key-caused frames bypass 16ms coalesce |
| Discoverability | New About → Controls screen documenting hold-* (lock), hold-# (mute), hold-LSK (quick), hold-END (power) |
| Tokens | `muted` lifted vs current `0x7BCF`; `accent2` cyan reserved for telemetry; one perfected default theme first, other 3 themes re-audited after |

Unchanged if adopted: app set (16), game logic, SD/Hex/Reader/Music/
Photos roles, boot/lock/power state machines, drivers. Optional later
follow-up (not in this proposal): unify file viewers under Files.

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

## Screen inventory (36 renders in `out/`)

01 boot · 02 home peek · 03 home+countdown · 04 home low-bat+toast ·
05 launcher · 06 lock · 07 off-charge · 08 settings/display ·
09 settings/sound · 10 settings/diagnostics (new) · 11 files ·
12 files sheet · 13 hex · 14 reader list · 15 reader text · 16 music ·
17 photos grid · 18 image viewer · 19 signal · 20 stopwatch ·
21 calculator · 22 countdown · 23 calendar · 24 monitor · 25 input lab ·
26 torch tools · 27 snake · 28 simon · 29 about · 30 controls (new) ·
31 text entry · 32 quick sheet · 33 power menu · 34 confirm modal ·
35 files marquee (v2) · 36 volume OSD (v2)

## Decision checklist (for review feedback)

1. Home peek rail: keep, or prefer previous 3-tile deck?
2. Hero clock size on Home vs telemetry density (BAT bar/SD/AUX)?
3. Toggle pills (filled vs outline) — clear enough at native size?
4. Filename budget: 12 chars + `~` at 9px, or smaller font for more chars?
5. Settings diagnostics subscene: worth the extra navigation level?
6. Default accent ice-blue `#3E9BFF` on deep navy — right brightness, or deeper/softer?
7. Any screen to drop/merge (e.g. viewers under Files)?
8. Motion durations acceptable before prototyping exits in firmware?

## If adopted — implementation order

1. P1 tokens/icons/truncation helpers + Files/Settings rows (simulator shots).
2. P2 Home peek rail + hero clock, Settings value column/pills, Diagnostics subscene.
3. P3 overlay exit animations + key-frame immediacy + Home cold-boot-only stagger.
4. Verify: `make -C simulator clean run` (update counted-tap scenarios),
   `make -C firmware` + layer check, HW smoke on both panels
   (ST7735S/GC9106 contrast differs), re-measure UI task HWM.
