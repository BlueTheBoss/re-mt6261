# Changelog

All notable changes to this project are documented here.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

History before this file started is recorded in `git log` and `docs/reports/`.

## [Unreleased]

### Added

- **Current-state polish (2026-12-23):** recovered and replayed the stock DSP
  audio DM init tables; the PCM playback path now requests DSP start after
  route/ring setup (hardware still remains at INIT with no geometry/audio).
  Added directory rename and safe empty-folder deletion, explicit save-error
  feedback in persistent apps, Calendar reminder popups, visible Last Crash
  navigation/status, and Quick Settings dirty tracking so unchanged opens do
  not erase NOR. Added simulator scenarios for Date Fmt, crash-record state,
  and Quick Settings NOR-save behavior. Flasher TUI supports running-firmware
  self-update and a live version/PCM probe; `lava_dbg.py` supports direct bulk
  USB when no CDC tty is present.

- **Performance pass** (2026-12-22, HW-confirmed "feels faster"): AHB
  cache re-enabled for the XIP flash window (background stays
  uncached for DMA coherence; SFI writes invalidate), framebuffer
  block cached via a dedicated `.psram_fb` MPU region, JPEG decoder
  moved off uncached `.psram_text` (~12x photo decode), 9-bit huffman
  fast path + IDCT skip for unsampled blocks + restart-marker-safe bit
  reader, inflate moved to cached XIP, word-wise frame diff scan,
  mirror only the pushed span, PNG scaler without per-row/per-pixel
  divides, glyph clip hoisting, and time-driven scenes (clocks,
  countdown, pomodoro, stopwatch, TOTP, music) repaint without a
  keypress. Simulator renders stay byte-identical (pure optimizations).
- **Phase 1 completion & Phase 2 record store/apps/security** (2026-12-22,
  code-complete; HW verification deferred): versioned record store
  (`services/store.h/.c`, `/STORE.DAT` SD backend, `test-store` in
  `make check`); Phonebook, Notes, Meditation and Calendar-events apps
  on the store; popup queue wired into the shell (charger/low-battery/
  alarm pushes, lock/charging/DND state flags); Home music pill from
  `audio_wav_info()`; `sys_cfg` v2 (phone modes NORMAL/OFFLINE/DND with
  status-bar indicator, DMY/MDY date format on Home, first-run
  onboarding gate, lock PIN with hashed storage + lock-screen entry,
  v1→v2 NOR migration) and factory reset wiping user records.
  Pre-existing: `fw_ram_sched.bin` does not link at HEAD (SVC stack
  budget assert, outside `all`/CI).

- **Proton Authenticator JSON import & TOTP upgrades** (`auth2fa.h/.c`,
  `ui_shell.c`, `test_totp.c`): streaming parser for Proton Authenticator
  `entries[].content.uri` (`otpauth://totp/...` with JSON escapes, URL
  percent-decoding, `+`-separated Base32 secrets, `AUTH_MAX_ENTRIES = 32`,
  `AUTH_SECRET_MAX = 48`), `*` Move Mode reordering persisted to `/SD/APPORD.TXT`
  / `/SD/AUTH.TXT`, and battery-backed UTC timezone offset in `RTC_SPAR0`
  (`0xA0710060`) so TOTP codes use true UTC.
- **USB date/time sync & SD upload** (`main.c`, `lava_dbg.py`): `timesync`
  v2 command (with local time + UTC offset minutes), `sync-watch` daemon
  for auto-sync on USB connect, and `sdput` + `lava_dbg.py sd put` for
  chunked SD file transfers.
- **App list reordering & Settings customizations** (`ui_shell.c`): `MOVE`
  softkey in the Apps drawer to reorder apps (persisted to `/SD/APPORD.TXT`),
  plus `Timezone` and `Reset Apps` rows under Settings › `SYSTEM`.
- **Full-featured Music Player** (`audio_wav.h/.c`, `ui_shell.c`): scans
  `/MUSIC`, `/AUDIO`, and `/SD` root (up to 24 `.WAV` tracks), `1/3` prev/next
  track, `4/6` ±10 s seeking via `sd_seek_sector()`, `*` play modes
  (`SEQ`/`ALL`/`1`/`SHF`) with auto-advance, and `#` Now-Playing view with
  8-band EQ and format metadata.
- **Crisp UI bitmap fonts** (`ui_core.h/.c`): uniform-stroke `6x9` `FONT_BODY`
  (`UI_FONT_BODY_ADV = 7`), crisp `5x7` `FONT_MICRO`, and native `14x22`
  anti-aliased `FONT_HERO` digits.

### Fixed

- **Settings-triggered device crashes:** replaced erase-on-every-save NOR
  settings writes with a two-sector append journal. Persistent changes now
  program a CRC-protected record without sector erase; rotation erases only a
  full inactive sector while the current config remains valid. Added torn
  record recovery, sequence-wrap handling, and simulator coverage for reload
  and sector rotation.

- **Photos app stack overflow** (`img_dec.c`): moved `sd_file_t raw[32]`
  (`>2 KB`) out of the `1536 B` UI stack into `.psram_bss`.
- **Authenticator crash on open** (`sha1.c`, `auth2fa.c`, `ui_shell.c`):
  moved SHA-1/HOTP scratch buffers (`~700 B`) into `.psram_bss`, avoided
  `g_root_scan` aliasing in `auth_load()`, and added list scrolling. Removed
  the unused `COPY` button from `SCENE_AUTH_DETAIL`.
- **RTC clock & date setting** (`ui_shell.c`, `simulator/main.c`): fixed
  MT6261 binary `RTC_TC_*` register read/write (was treating binary as BCD,
  causing `34s -> 30s` jumps) and added `RTC_WRTGR` + `CBUSY` commit wait.
- **Battery stability & 100% indicator** (`ui_power.c`, `ui_shell.c`):
  strengthened VBAT EMA to `15/16` (~32 s), added `10 s` slew-rate limiting
  and `2%`/`5%` deadband hysteresis, and widened status-bar battery box to
  `19x9` for symmetric `1 px` inner padding at 100%.
- **UI smoothness & power menu** (`lcd.c`, `ui_core.c`, `ui_shell.c`, `main.c`):
  tightened `sif_wait_ticks` (`24 -> 15` on ST7735S), `64`-row flush bands,
  `5 ms` `vUITask` cadence, `12 ms` frame gate, `140 ms`/`180 ms` animations,
  and `5 s` (`5000 ms`) `KEY_END` hold for the power menu.
- **SD write busy wait** (`hal/sd.c`): wait on `SDC_STA & 0x8001u` (DAT0
  programming busy) in `sd_write_sector()`.

- Static message bus and cooperative service registry (`services/bus.h/.c`):
  fixed-size messages from a PSRAM pool, channel multicast + unicast,
  topological service init with logged failures, reverse-order deinit, and a
  host test (`test-bus`). No locks: the kernel is cooperative.
- Keyed settings service (`services/settings.h/.c`): get/set over `sys_cfg_t`
  with UI-matched clamps, no-op on unchanged values, A/B NOR persistence, and
  a `BUS_CH_CFG` change broadcast; host test (`test-settings`).
- USB console `set <key> <value>` / `get <key>` commands; the shell subscribes
  to `BUS_CH_CFG` and reapplies the config, so console changes take effect
  live (verified in the simulator: theme 0 → 9 applied through the bus).
- `make -C firmware check` gate: layer-boundary check plus all host tests,
  with the tests listed explicitly so a skipped test fails loudly.
- GitHub Actions CI (`.github/workflows/ci.yml`): firmware build, host checks
  and simulator compile.
- Build identity (`GIT_HASH`, `BUILD_DATE`) embedded in the `ver` console
  command, the About screen and the boot splash (`firmware/version.h`,
  `VER_DEFS` in the Makefile).
- `uidump` USB console command: scene stack, focused row and visible list
  labels as one line, for scripted simulator/device testing
  (`ui_app_debug_dump()`).
- `.clang-format` matching the house style, and this changelog.
- OS log severity levels (`os_log_lvl`, global + per-tag module
  overrides, USB `loglevel` command) with a host test (`test-log`).
- The OS-log ring now lives in `.noinit`, so lines survive a crash or
  reset: clean shutdown flushes `LOG.TXT` to SD, the boot after a crash
  flushes `CRASH.TXT`, both with a `KOZO OS <hash> <date> reason= task=`
  header.
- Scene/app registry (`services/scene.h/.c`) with an app manifest
  (`apps/apps.c`) and a shell-internals seam (`services/ui_internal.h`);
  the Calculator is the first app moved out of `ui_shell.c`
  (`apps/app_calc.c`, verified by pixel-identical simulator output).

### Changed

- Watchdog feeding is now gated on kernel watchdog health: the heartbeat
  task stops kicking the WDT while any task is wedged, so a hung task
  resets the device instead of being hidden. The heartbeat also samples
  per-task stack high-water marks and activity counters into the OS log
  every 30 s.
- Shutdown and reboot have single owners (`sys_power_off`/`sys_do_reset`
  in the shell): every exit path logs its reason and deinits the service
  registry in reverse init order first.
