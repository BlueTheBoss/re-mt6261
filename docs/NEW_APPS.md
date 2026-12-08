# New apps & games — design spec (7 apps + 2 games)

**Status: IMPLEMENTED 2026-12-09** (all 9; builds clean, 75-shot
simulator verified, flash image `fw_flash_gfh.bin` SHA256
78acced4…). Implementation deviations are documented in-code at
each screen. Decisions taken during implementation:
- Calculator RSK owns backspace/clear-all via `handle_key`
  exemption; Calendar RSK stays BACK (`#` = next month).
- Countdown wins the Home strip over Stopwatch while running.
- Monitor snapshot buffer + SD sector buffers + Calculator/
  Calendar state live in `.psram_bss` (SVC margin preserved).
- Reader RSK in TEXT returns to list (conditional exemption);
  `HEAD ONLY` honesty footer for >512 B files.

Every item below is specified *before* code: purpose, screen
anatomy (old-style geometry), all interaction states, feedback
budget, persistence, and failure/edge behavior. Nothing ships
unless each state is drawn and verified in the simulator.

Global rules (inherit from `docs/DESIGN.md`):
- Viewport `y14..143`, status bar + softkeys are chrome drawn by
  the shell; screens draw only inside the viewport clip.
- All new state >16 B lives in `.psram_bss` (SVC margin is
  exactly 1024 B — no new SRAM statics beyond tiny latched flags,
  and PSRAM statics must be explicitly initialized before first
  read because `.psram_bss` is `NOLOAD`).
- Zero `float`/`double`, zero `malloc/free`, zero `delay_ms()`.
- Animations respect `ui_anim_ms()` (OFF = instant, REDUCED = ½).
- Focus = accent card_nb pill/button; errors = err color + FB_BUMP;
  confirm destructive actions default to Cancel.

Registration (all 9): `SCENE_*` ids appended before `SCENE_COUNT`,
`APPS[]` grows 5 → 14, `APP_COUNT` 14. Deck window logic
(3 visible, `deck_start`) already handles N>3; drawer list scrolls
(5 visible, page step ±5). Home digits 1–5 still select deck slots
1–5 (Files/Sig/Setup/Timer/About keep their positions — new apps
slot *after* them so existing muscle memory and sim shots 01–32
stay stable). New order:

```
0 Files   1 Signal   2 Settings   3 Stopwatch   4 About
5 Calculator  6 Countdown  7 Calendar  8 Reader  9 Monitor
10 Input Lab  11 Torch Tools  12 Snake (game)  13 Simon (game)
```

Short names (deck tiles, ≤5 chars at MICRO 6px in 32px box):
`CALC, COUNT, CAL, READ, MON, LAB, TORCH, SNAKE, SIMON`.

---

## 1. Calculator (`CALC`)

**Purpose:** proper 4-function calculator that feels like hardware,
not a demo — chained operations, error states, big legible digits.

**Anatomy** (viewport):
- Expression line (MICRO, muted, right-aligned): `12 + 34` while
  typing; shows full `a op b =` briefly after `=`.
- Result (HERO, fg): current entry or result, right-aligned.
  HERO advance is fixed 16 px/glyph → max 7 glyphs visible
  (`-999999` fits: 7×16=112 ≤ 116 inner width). Longer results
  scroll-left (last 7 glyphs) — never clipped mid-digit.
- Operator row (BODY chips): `+ − × ÷` as 4 small cards; active
  operator = accent fill. `=` chip accent2 when armed.
- Softkeys: `CLR | = | BKSP` (labelled by shell wiring below).

**States:**
- Entry: digits append (max 6 digits + sign), `*` toggles sign
  (leading `-`), `#` cycles `±`/`%`? — keep simple: `*` = sign
  toggle, `#` = percent (value/100, integer: `v/100` with
  remainder shown via `.`? No fractions on this HW — percent
  truncates and expression line notes it. Document truncation,
  don't fake decimals.)
- Operator press with pending operand: evaluates chain first
  (`2+3+` → `5 +`), standard calculator behavior.
- `=` evaluates, shows `a op b =` + result; pressing `=` again
  repeats last op.
- Digit after `=`: starts fresh entry (expression clears).
- Errors: div-by-zero and overflow (>999999 or <-999999) →
  display `ERROR` (HERO), err color flash 600 ms, FB_BUMP,
  expression line shows `DIV BY ZERO` / `OVERFLOW`; any digit
  clears to `0`.
- Empty/zero: display `0`; leading zeros collapse (`007` → `7`).

**Keys:** `0-9` digits (PRESS; REPEAT ignored except long-press
clear-all on RSK), `UP`=+, `DOWN`=−, `LEFT`=×, `RIGHT`=÷,
`OK`/`CALL`=`=`, `LSK`=clear-entry, `RSK` PRESS=backspace,
RSK LONG=clear-all (needs LONG plumbing check in key dispatch —
if LONG doesn't reach scene handlers, use double-tap timing
statically; decide at implementation and document), `END`=home.

**Feedback:** FB_CLICK on `=`, FB_NAV on digit entry (throttled:
only first digit of a run? No — every digit, it's a calculator,
the beep *is* the key travel), FB_BUMP on error/clamp.
Result change animates: digits pop +2px y settle via
`ui_press_step`-style offset for 120 ms (reuse glide-free offset
state). No persistence (RAM only, by design).

**Data:** `int32` accumulator + entry buffer (chars, PSRAM not
needed — <32 B, but goes to `.psram_bss` anyway per rule with
explicit init in `on_scene_enter`).

## 2. Countdown Timer (`COUNT`)

**Purpose:** kitchen-style countdown that keeps running in the
background and *finds you* — banner + beeps on finish.

**Anatomy:**
- HERO `MM:SS` centered in elev card (like Stopwatch).
- Preset chips row: `1M 5M 10M 15M` small cards; active = accent.
- State line (MICRO): `READY` / `RUNNING` (accent2, pulses 2 Hz) /
  `DONE` (ok) / `PAUSED`.
- Softkeys: `START/STOP | +1M | BACK`.

**States:**
- Idle (`READY`): `00:05:00` default 5:00. ◀▶ adjust ±1 min
  (clamp 0:10–99:59), ▲▼ ±10 min. Chips jump presets.
  FB_NAV per step, FB_BUMP at clamp.
- Running: counts down; leaving the scene keeps it running
  (background service like Stopwatch). Finish: FB_NOTIFY triad
  (`FB_POWER_ON` shape), banner `TIMER DONE`, strip shows
  `TMR` countdown on Home (shares strip with stopwatch —
  priority: whichever finishes sooner; if both run, strip shows
  `TMR` = stopwatch and banner covers timer finish).
- Paused: holds remainder; resume continues.
- Done: display flashes `DONE` (err→ok alternate 1 Hz for 3 s),
  any key stops flash → READY with last duration kept.
- Zero-length start: FB_BUMP + toast `SET TIME`.

**Keys:** OK=start/pause, LSK=start/stop toggle (with RSK=back
per shell contract — resolve at implementation: softkeys are
`START` center, `+1M` left? Final: LSK=`-1M`, OK=`START/STOP`,
RSK=`BACK` default; `+1M` via ▲. Document in code.)

**Data:** deadline/remaining in PSRAM statics (`uint32` ms +
state byte + preset idx), explicitly initialized on first enter.
Service tick lives in `tick_periodic`-adjacent shell code the
home agent already owns — coordinate: countdown finish banner
fires from there regardless of current scene (except lock/sleep:
banner queues, beeps play, visual waits for wake — spec §5).

## 3. Calendar (`CAL`)

**Purpose:** correct month view for the actual RTC date, with
today impossible to miss. No editing (RTC writes stay in
Settings), no events (nowhere to store them honestly).

**Anatomy:**
- Accent header bar: `DECEMBER 2026` (BODY, accent_fg) + `TODAY 08`
  right-aligned MICRO on the bar.
- Weekday row MICRO muted: `MO TU WE TH FR SA SU`.
- Grid: 7 cols × 6 rows of 8 px cells (MICRO digits centered):
  56×48 block centered. Today = accent fill square + accent_fg
  digit. Selected (if browsing away from current month, cursor
  starts on today) = ink border box. Days outside month: muted
  `·` dots (not blank — keeps grid rhythm).
- Footer line (MICRO muted): `08.12.2026 · MONDAY` (weekday of
  selected day, full word).

**States:**
- Open: current RTC month, cursor = today.
- ◀▶ move day ∓1 (wraps across months), ▲▼ ∓7 days, `OK` snaps
  cursor back to today (FB_CLICK), `LSK`/`RSK` month ∓1 (RSK is
  BACK in shell contract — use LSK=prev month, `#`=next month,
  `*`=today). Long-press ▲▼ month jump (if LONG plumbing allows;
  else skip — document).
- Bounds: clamp years 2000–2099 (RTC 2-digit year), FB_BUMP at
  edges. Invalid RTC (battery pulled) → `NO RTC` state: shows
  uptime-based fake date? No — honest empty state: header
  `NO RTC`, grid blank muted, footer `SET TIME IN SETTINGS`.

**Math (verify at implementation):** days-in-month table with
leap rule `(y%4==0 && y%100!=0) || y%400==0`; weekday via
days-since-2000-01-01 (a Saturday) mod 7 — unit-test in sim
against known dates (2026-12-08 = Tuesday).

**Feedback:** cursor move = FB_NAV + 1px slide (cell highlight
glides via `ui_glide_t` on x/y — reuse list glide pattern with
2D endpoints: glide struct holds y only; extend locally with
x_glide or snap x + glide y. Decide: snap is fine at 8px cells,
glide y only). Month change = scene-strip slide (reuse
transition machinery? No — local 120 ms x-slide of grid via
view offset is global... skip; use fade via bg re-fill is
impossible mid-frame. Accept snap + FB_CLICK for month jumps,
document.)

## 4. Text Reader (`READ`)

**Purpose:** actually read `.TXT` files from the card — the
honest version of "music/files" promise. Read-only because the
HAL is read-only.

**Anatomy:**
- Entry: file list filtered to `.TXT` (case-insensitive ext),
  header bar `/SD/TXT/`, rows: name (BODY, ellipsis after 8
  chars + `.`), size right. Empty → `NO TEXT FILES` + hint
  `PUT .TXT ON CARD`. No card → `NO SD CARD` (reuse Files).
- Reader: header bar = filename (MICRO, truncated). Body =
  surface card, MICRO text wrapped at 19 chars/line (114px/
  6px), 11 lines/page (9px line height + 3px leading in
  130px viewport below header). Scrollbar right. Footer:
  `PAGE 2/3 · 1.2K` muted.
- Line wrapping: word-wrap (break at last space before limit;
  over-long words hard-break). `\r\n` and `\n` both handled;
  tabs → 1 space; non-printable → `.` (like Hex).

**States:**
- ▲▼ scroll 1 line, `*`/`#` page ∓, OK = jump top↕toggle?
  (OK toggles auto-scroll play/pause at 1 line/150 ms — nice
  touch, cheap state) — decide: auto-scroll ON by default is
  annoying in screenshots; default paused, OK toggles (FB_CLICK).
- End of buffer: `— END OF HEAD —` line (honest: only first
  512 B loaded via `sd_read_file_head`; files >512 B note
  `HEAD ONLY` in footer). Do not pretend full-file support.
- Non-UTF8/binary junk: renders dots, still readable-ish; no
  error state needed.

**Data:** reuses `g_hex_buf`? No — hex buffer is 512 B shared;
reader needs its own 512 B PSRAM buffer `g_read_buf` +
`g_read_len`, loaded on enter via `sd_read_file_head(idx)`.
Wrap state recomputed per draw from buffer offset (pure
function of scroll line — no persistent wrap cache).

**Keys:** ▲▼ scroll, `*`/`#` page, OK play/pause, LSK top,
RSK back (shell), END home.

## 5. System Monitor (`MON`)

**Purpose:** the debug screen users actually want — heap,
task stacks, tick health — without USB attached.

**Anatomy:**
- Elev card, label/value rows (tel_cell pattern, separators
  like About): `HEAP FREE`, `HEAP USED`, `HB HWM`, `BAT HWM`,
  `UI HWM`, `USB HWM`, `TICK`, `UPTIME`, `SVC STACK`.
- Header accent bar `SYSTEM`.
- Values update 2 Hz (tick redraw already exists for 500 ms
  phase; add 500 ms values refresh while scene active).
- Overflows/warnings: any task HWM < 8 words → value in err
  color + `LOW` suffix; heap free < 256 B → err. This is the
  early-warning screen for the stack-margin problem.

**States:** read-only. No card → same rows (heap/tasks exist
regardless). `portHeapStats` may be absent in RAM-sched (weak
symbol, already handled by `heap_avail()` helper — reuse it).
Task snapshot via `kernel_task_snapshot` where linked; guard
with existing weak/NULL patterns from `draw_about`/diag code.
If snapshot unavailable: row shows `-` (never fake numbers).

**Keys:** none except RSK/END exit. (This is a *viewing* screen;
any keypress other than exit = FB_BUMP? No — silent no-op.
Silent.)

## 6. Input Lab (`LAB`)

**Purpose:** make the input pipeline visible — the screen that
proves debounce/repeat/long timings and catches stuck keys.

**Anatomy:**
- Big last-key readout: HERO-ish key name (`OK`, `LSK`, `5`,
  `STAR`) centered in elev card + state chip (`PRESS` accent /
  `REPEAT` accent2 / `LONG` warn / `RELEASE` muted).
- Held-duration bar: segmented bar filling over 600 ms to LONG,
  then steady; resets on release. Label `HOLD 0.42S` tabular.
- Event log (MICRO, last 8): `12:03:441 OK PRESS` — mm:ss.mmm
  timestamp at event time. Newest at top, accent2; older muted.
- Footer hint: `PRESS ANY KEY`.

**States:**
- Idle (no key ever): `—` glyph, log shows `NO EVENTS YET`.
- Held key: bar animates (redraw via `ui_input_is_held` poll in
  tick — needs a 10 ms redraw while held; same pattern as lock
  star tracking), state flips PRESS→(600 ms)LONG→REPEATs log.
- Stuck-key guard demo: hold >12 s → `STUCK GUARD` warn line
  appears (log entry `GUARD` — log comes from `ui_input` events;
  guard state read via `ui_input_is_held`+`held_ms` >12000).

**Data:** ring of 8 × {key, ev, t_ms} in PSRAM, fed from
`handle_key` path — integration point: shell feeds lab BEFORE
scene dispatch (observe-only tap in `drain_keys`/`handle_key`
entry; must not consume events). Explicit init on first enter.
Cap: if tap plumbing proves invasive, fallback = poll
`ui_input_is_held` per key per tick to synthesize PRESS/RELEASE
edges (misses REPEAT/LONG distinction — document downgrade).

## 7. Torch Tools (`TORCH`)

**Purpose:** flashlight patterns — the torch becomes a tool,
not a toggle.

**Anatomy:**
- Pattern list (3 rows, gliding pill): `STEADY`, `STROBE 2HZ`,
  `SOS ··· −−− ···` (dots/dashes as drawn segments, not text
  glyphs that may not exist — draw with fill_rects).
- Live preview cell: big torch square (accent when on) that
  mirrors current output in real time.
- Status line: `RUNNING`/`STOPPED` + elapsed.
- Safety footer (MICRO muted): `AUTO-OFF 2 MIN` — hard rule,
  see below.

**States:**
- Select pattern (▲▼), OK toggles run/stop. Running: torch
  follows pattern; beeps match steps (SOS: short=1400Hz 60 ms,
  dash=2000 Hz 180 ms — reuse FB sequencer pitches via direct
  `audio_beep` calls at step edges, bounded short).
- Strobe rate fixed 2 Hz (visible blink, not photosensitive-
  hostile seizure rates; no faster modes offered).
- Auto-off after 120 s continuous run (any pattern): stop +
  banner `TORCH AUTO-OFF`. Any key (except RSK/END exit) also
  stops pattern but stays in scene.
- Exit scene (RSK): pattern stops, torch off. (Steady torch
  from Home RSK remains independent — Tools is a separate path;
  document in screen footer `HOME RSK = STEADY`.)

**Timing:** step machine in tick (shell tick already runs);
pattern state = {mode, next_edge_ms, step_idx} PSRAM statics,
explicit init on enter. SOS table: `on 180, off 180` ×3,
`off 540`, `on 540` ×3, `off 540`, repeat = 17 steps.

## 8. Game: Snake (`SNAKE`)

**Purpose:** the genre-table snake — tight controls, readable
at 128×160, score chase with best-score bragging rights on Home
strip after a game.

**Anatomy:**
- Playfield card_nb surface (4,18,120,104): grid 14×12 cells
  of 8 px (112×96) centered with 1px grid dots (border color,
  sparse — every cell corner dot like Signal grid).
- Snake: accent segments (filled 6×6 inside cells), head =
  accent + bg eye pixels (direction-aware pair). Food:
  accent2 6×6 diamond (draw as plus/diamond rects). Bonus food
  every 5 foods: ok-color, disappears after 40 steps.
- HUD line above field: `SCORE 0120 · BEST 0340` MICRO.
  Speed shown as `LVL 3`.
- States overlaid in field center: `READY — OK TO START`,
  `PAUSED` (any non-dir key while running), `GAME OVER`
  + final score + `OK RETRY`.

**Rules:**
- Start: length 3 center, moving right, speed 1 step/140 ms
  → −6 ms per level (min 70 ms), level up every 5 food.
- Direction changes queue (max 2 pending, no 180° reversals).
  Input latched per tick step (latest valid wins).
- Walls = death (no wrap mode — keep one classic rule).
  Self-collision = death. Food +10, bonus +50.
- Pause automatically when scene not top (pop = freeze state,
  resume on re-enter if in-game; game over resets on enter).
- SLEEP/DIMMED: tick continues (it's just state) but redraw
  gates handle visuals; torch/beep none. Death jingle:
  descending `FB_POWER_OFF` shape. Food blip: short 1600 Hz
  via FB sequencer step? Direct `audio_beep(1600,30)` at eat
  moment (bounded). Level-up: two-tone.

**Data:** snake as ring of {x,y} in PSRAM (max 168 cells ×
2 B), food pos, dir queue, score/best (RAM only), timing
statics. Explicit init on enter (READY state writes all).

**Death edge cases:** pause-on-pop must not tick; game over
state persists until OK/RSK; best updates live.

## 9. Game: Simon (`SIMON`)

**Purpose:** memory beeps — the one game this hardware (speaker
+ 4-way pad) was born for.

**Anatomy:**
- 4 tiles in 2×2 (44×44 cards, gap 4): TL=ok(green) `◀`,
  TR=warn(amber) `▲`, BL=err(red) `▼`, BR=accent(orange) `▶`.
  Wait — map tiles to D-pad physically: TL=LEFT(ok), TR=UP(warn),
  BL=DOWN(err), BR=RIGHT(accent) so the pad mirrors the screen.
  Each tile has a direction glyph (BODY `< ^ v >` — `v` glyph
  exists? BODY folds lowercase→upper V — use drawn triangles
  via fill_rects to avoid glyph ambiguity; simple 5×7 triangle
  bitmaps).
- Center status: `WATCH` / `YOUR TURN` / `ROUND n` / `GAME OVER`.
- Score line top: `ROUND 07 · BEST 12` (RAM best).

**Flow (state machine):**
1. `READY`: tiles dim, `OK TO START` prompt → OK.
2. `SHOW`: sequence plays back — tile lights (accent fill swap
   + tone: TL 440, TR 660, BL 880, BR 1320 Hz, 180 ms each,
   90 ms gap; round >8: 140 ms on). Input ignored except END
   (abort to READY), any press = soft bump sound? Silent.
3. `INPUT`: player repeats; correct tile → light+tone+(press
   shift via held poll); wrong → err buzz (descending), state
   GAMEOVER with score; complete → round++, append step,
   FB triad, back to SHOW after 600 ms.
4. `GAMEOVER`: `SCORE n` HERO, `OK = RETRY`, RSK exit.
- Pattern max 32 steps (PSRAM byte ring + len), explicit init.
- Aborting mid-SHOW with END returns to READY (pattern kept?
  regenerate fresh on next start — simpler and honest).

**Feedback:** tones via `audio_beep` at step edges only
(bounded 180 ms — same caveat as FB; acceptable for a game
whose steps are ≥270 ms apart). Tiles press-shift on held key.

**Edge cases:** pause when scene pops (freeze mid-state,
resume on re-enter; SHOW sequence restarts from step 0 on
re-enter if it was mid-show — document). Sleep during play:
state preserved, tones don't fire while panel off (tick still
runs — gate beeps on `ui_power_state()==ACTIVE`).

---

## Implementation order

1. **Phase 0 (integrator/me):** scene ids + APPS rows + icons +
   deck window already N-ready + sim baseline re-run. Stub
   screens (About layout) so nothing breaks.
2. **Batch A (parallel):** Calculator, Calendar, Input Lab.
3. **Batch B (parallel):** Countdown (+service strip), Monitor,
   Torch Tools.
4. **Batch C (parallel):** Reader, Snake, Simon.
5. **Integrate:** fix cross-agent mismatches, SVC margin check
   (move anything new to PSRAM), all-target build.
6. **Verify:** simulator shots for every screen × states
   (calc error/busy, calendar months, reader wrap/page, monitor
   low-heap coloring can't trigger in sim — code-review it),
   games mid-play + game-over frames; inspect every PNG; iterate
   on anything cheap-looking.
7. **Flash + HW smoke** with user (console `tasks` watermark).

## Open decisions to resolve at implementation (document in code)

- RSK LONG plumbing for Calculator clear-all (fallback: `#`
  long-press clear-all, also needs LONG — else double-tap).
- Countdown softkey assignment (see §2 Key note).
- Input Lab tap point (handle_key tap vs held-poll fallback).
- Simon tile glyphs (drawn triangles vs BODY chars).
