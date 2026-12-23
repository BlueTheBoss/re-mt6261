# Lava A3 UI simulator

Host-side simulator for the MT6261 hybrid UI (old design language,
new engine — see ../docs/DESIGN.md). It compiles the **real**
firmware UI sources (`ui_core.c`, `ui_input.c`, `ui_power.c`,
`ui_shell.c`) against stub HAL implementations, drives them with
scripted key / timing / battery / RTC sequences, and screenshots
exactly what the LCD stub receives through the real dirty-rect flush
path (`lcd_set_window` + `lcd_push_pixels`) — so images show what
would be on the panel before flashing.

## Run

```sh
make -C simulator run     # build, capture shots, render PNGs
```

Outputs in `simulator/out/`:

- `NN_<scene>.png` — 512×640 (4× nearest-neighbour) per scenario,
  brightness scaled by the recorded backlight level (off = black)
- `contact_sheet.png` — all shots on one sheet (lexical order, so
  frame-sequence frames sit together; current run captures 110 shots
  (about 28 rows at 4 columns)
- `index.html` — gallery page

`render.py` deletes stale `*.png` files in `out/` that have no matching
`.ppm` (except `contact_sheet.png`, which it regenerates), so renamed
or removed shots from older runs don't linger in the gallery.

## Motion / frame sequences

`sim_shot_seq(prefix, count, step_ms)` writes `prefix_00.ppm` at the
current sim time, then one frame every `step_ms` (`sim_advance_frames`
between frames; no advance after the last frame). Scenarios, appended
after the original 23 shots (existing names/numbers unchanged):

- `00_boot_00..05` — right after `ui_app_init()`, every 200 ms
  (t = 0…1000 ms) across the boot splash; shot 01 still lands at
  t = 1500 ms.
- `29_deck_glide_00..04` — Home deck focus glide after one RIGHT tap.
- `30_settings_in_00..04` — 140 ms scene transition, digit-3 Settings
  launch from Home.
- `31_ok_pressed` — OK held down (no release) for 60 ms: pressed
  tile/softkey state; the release that follows launches the app and
  the script returns Home.
- `32_list_glide_00..04` — launcher pill glide after DOWN.

Sequences use a press+release at one 10 ms tick followed by 40 ms
frames, so frame `_00` is the glide onset and `_01..` are mid-motion —
`sim_tap()`'s settle would finish a 120–140 ms glide/transition before
frame 0.

## How it works

- `stubs.c` — fake LCD panel (128×160 RGB565), fake SD card
  (mounted, 5 root entries incl. an AUDIO directory), audio/torch/headset/USB/NOR/os_log stubs.
- `main.c` — scenario script: boots the UI, then walks Home (all 4
  themes, telemetry deck), Launcher (list + grid), Files → Hex,
  Settings, Signal scope, Stopwatch, About, Quick Sheet, Power Menu,
  Lock, headset/low-battery/charging edges, dim/first-click-wake, and
  the boot/deck/transition/pressed/list-glide motion frame sequences
  above. It also exercises the Date Fmt OK action (DMY → MDY), confirms
  the resulting Home date rendering, opens Last Crash with no record,
  and asserts that closing untouched Quick Settings makes no NOR erase
  attempt while a real setting change causes exactly one deferred save.
- MMIO window: the real `hal/mt6261.h` macros dereference absolute
  `0xA0xxxxxx` addresses; the harness `mmap`s `0xA0000000` (16 MB,
  `MAP_FIXED_NOREPLACE`) anonymously and advances `GPT4_DAT` in
  `sim_advance()` so `gpt4_now_ms()` returns simulated time.
- `.psram_bss` backbuffer/snapshot sections are placed by the host
  linker as ordinary writable sections.

Set `SIM_VERBOSE=1` to forward `usb_printf` to stderr.


## Coverage (110 shots)

Scenarios 01–32: home/deck, themes, torch, launcher, Files/Hex,
Settings, Signal, Stopwatch, About, Quick Sheet, Power Menu, lock,
headset, low-battery, charging, dim/wake, plus motion sequences
(boot, deck/settings/list glides, OK-pressed).
33–44: per-theme home shots, deep settings scroll, lock hold/shake,
low-battery 15%, charge-done, Files action sheet. Later scenarios cover
calculator/calendar/music/authenticator/alarm/Pomodoro, Files save/delete/
rename, RTC tabs, Date Fmt and crash-record states, plus the Quick Settings
NOR-save regression assertions in the run log. Stale PNGs from older runs
are auto-deleted by render.py.
