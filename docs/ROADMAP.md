# Roadmap — re-mt6261 (`KOZO OS` / Lava A3)

Integrated plan combining verified hardware status (`master` @ `d1fd9cf`+) with the **MuditaOS vs re-mt6261 gap analysis** (2026-12-20, @Irfan; updated 2026-12-22).

> **Hard constraints (MT6261):** 4,608 B FreeRTOS heap (`864 B` free right now), ~12 KB usable SYSRAM (`432 B` main SVC stack free), cooperative scheduler (`configUSE_PREEMPTION=0`), 4 MB PSRAM (`~2.1 MB` free in `.psram_bss`), 4 MB Winbond W25Q32JV NOR (`0x1FC000–0x200000` writable pool below PSL lock at `0x200000`).
>
> **License rule:** MuditaOS is GPLv3. Reimplement architectural ideas only — **never copy MuditaOS source code**.

---

## Verified Baseline (Already Done)

- **Boot & fault handling:** separate ARM mode stacks, fault capture, `.noinit` crash record + `prev_crash_info()`, post-reset `ui_panic_show()`, cold-battery boot, watchdog heartbeat.
- **Storage:** NOR erase/program & A/B CRC32 settings persistence **HW-proven** (`0x1FC000–0x200000`, `nortest match=1`, `seq=6→7`). SD FAT32 + write path + **SD GDMA ch2 promoted** (`ctrl=0x0004001A`, `match=1` on MBR/VBR/root).
- **Stack & tooling:** `sd_dir_walk` (`−160 B`), `audio_wav_scan` (`−80 B`), and `usb_handle_line_v2` (`−216 B`) moved to `.psram_bss` (`USB hwm 21w → 75w`). Host UI simulator, 6 host tests (`test-*`), `check_layers.py`, `lava_flasher.py`, `lava_dbg.py`.
- **UI & apps (19):** 20 themes, diff-suppressed flush, T9 + symbol picker, lock screen, battery gauge, Home next-alarm fallback, Auth `/AUTH.TXT` plaintext warning. *(TOTP Authenticator has no MuditaOS counterpart.)*
- **Recent deltas since the gap analysis snapshot (`07ff8ce` → `b5461ad`):** SD GDMA ch2 promoted, USB/SD stack fixes landed, `dsp_boot_rc` surfaced (`dsp=0/-1`, phase-1 `0x82207400 == 0x5555` timeout, `0x83010800 == 0xA0180800 == 0x44`), WAV fast-path + 8-frame catch-up landed.

## Key Adaptation vs. MuditaOS

MuditaOS gives every `Service` its own thread with C++ heap messages and SQLite. **That does not fit MT6261.**

- **No service-per-thread:** only `864 B` FreeRTOS heap remains across 4 tasks (`HB`/`BAT`/`UI`/`USB`). Use a **static service table dispatched cooperatively** on the existing scheduler (zero new task stacks) with a **static message pool in `.psram_bss`**.
- **No SQLite / STL / `shared_ptr`:** use a fixed-size, versioned binary record store (schema version + migration hook per version) backed by SD (large datasets) or NOR (small config/indexes).
- **No AT-command cellular layer / E Ink / RT1051 power code / Mudita Center protocol / GPLv3 code.**

---

## Phased Plan

### Phase 0 — Zero-Risk Tooling & Hygiene (No HW Blocker) ✅ done 2026-12-20
- ✅ `make -C firmware check` target runs `check_layers.py` and all 6 host tests (explicit list so skipped tests fail loudly).
- ✅ GitHub Actions CI (`.github/workflows/ci.yml`): build `fw_ram.bin` + `fw_flash_gfh.bin`, run `make check`, compile `simulator`.
- ✅ Git commit hash + build date embedded in `ver`, About screen, and boot splash (`firmware/version.h`).
- ✅ `.clang-format` and `CHANGELOG.md` added.
- ✅ Lightweight USB `uidump` command (scene stack + focused row + visible labels) for scripted testing (`ui_app_debug_dump()`).

### Phase 1 — Static Message Bus, Services & Shell Split *(Highest Leverage)*
Unblocks every later phone feature and retires the 11.1k-line `ui_shell.c` maintenance bottleneck.
1. **Static message bus (`services/bus.h/.c`):** ✅ done 2026-12-20
   - Fixed-size `bus_msg_t` from a static pool in `.psram_bss` (no heap). ✅
   - `svc_t { name, deps, init, deinit, on_msg }` static table, topological init order at boot, logged failure if any service fails init. ✅
   - Async unicast + channel bitmask multicast (documented bus rules in `docs/DESIGN.md`: short non-blocking handlers, no `delay_ms`). ✅ (bus rules documented in `bus.h`; DESIGN.md entry pending)
2. **System manager & watchdog health:** ✅ done 2026-12-20
   - Single owner of boot/shutdown/reboot reasons calling each service's `deinit`. ✅ (`sys_power_off()`/`sys_do_reset()` in `ui_shell.c` funnel every exit path through `svc_deinit_all()`; reasons are logged)
   - Heartbeat kicks WDT only when all registered services report alive within their window. ✅ adapted: gated on the kernel's per-task loop-age watchdog (`kernel_watchdog_wedged()`), which measures actual task liveness instead of self-reports (all services run on the UI task in the cooperative model).
   - Periodic task stack HWM + CPU load sampling into `os_log`. ✅ every 30 s (`STK` per-task HWM, `LOAD` activity counters).
3. **Keyed Settings service:** ✅ done 2026-12-20
   - Keep existing `sys_cfg_t` A/B CRC32 NOR storage; add keyed get/set API that broadcasts change notifications over the bus. ✅ (`services/settings.h/.c`, USB `set`/`get`, shell subscribes on `BUS_CH_CFG`)
4. **Popup / notification queue & reusable widgets:** → in progress (2026-12-22)
   - Priority popup queue (`services/popup.h/.c`) with per-state filter (locked, charging, DND, in-call).
   - Reusable C widgets (`services/widgets.h/.c`: `list_view`, `value_row`, `check_row`, `progress_bar`, `text_field`).
5. **App / scene split & Phase 1 UI/App Overhaul:** → in progress (2026-12-22)
   - Define `scene_t { enter, leave, draw, key }` + app manifest table; split `ui_shell.c` incrementally.
   - ✅ Contract + registry (`services/scene.h/.c`), shell internals seam (`services/ui_internal.h`), app manifest (`apps/apps.c`), Advanced Scientific Calculator (`apps/app_calc.c` + `services/sci_math.c`, host-tested via `test-sci-math`: trig/hyperbolic/log/roots/factorial/constants/history/base converter), and unified `KEY_RSK`/`KEY_END` modular softkey/back navigation.
   - 🔄 **Expanded Phase 1 App & UX Overhaul (2026-12-22):**
     - **New Homescreen:** cleaner layout, quick stats/next-alarm/music-pill, quick-launch shortcuts.
     - **Categorized Settings:** group Settings into clean categories (`DISPLAY`, `SOUND`, `SYSTEM`, `STORAGE`, `DEVICE`).
     - **Replace/Remove Signal app:** replace dummy Signal screen with a useful **System Monitor** (`app_sysmon.c`: CPU/Heap/Stack/Battery/HW/SD/NOR).
     - **All-in-One Clock app (`app_clock.c`):** World Clock (IST, UTC, London, NY, Dubai, Tokyo, Sydney), Alarm, Stopwatch (laps), Countdown Timer, and Pomodoro in one tabbed hub.
     - **All-in-One Games Hub (`app_games.c`):** Snake, Simon, and 2048 with Easy/Normal/Hard difficulty, audio SFX/soundtracks, and persistent high scores (`/GAMES.DAT`).
     - **Calendar with Indian Holidays (`app_calendar.c`):** month grid, leap-year math, fixed & 2025–2027 Indian festival/national holidays, jump-to-today.
     - **Better Files (`app_files.c`):** breadcrumbs, SD space badge, sort/filter, type routing, Hex & Text viewers, rename/delete.
     - **Enhanced Reader (`app_reader.c`):** `.TXT`/`.MD`/`.CSV`/`.LOG` word-wrap, font size toggle, auto-scroll, progress bar, persistent bookmarks (`/READBM.DAT`).
     - **Enhanced Photos (`app_photos.c`):** cached `.psram_bss` decode, 1:1/2x zoom & pan, 3s slideshow, multi-frame GIF, EXIF/info card.
     - **iPod-inspired Music app (`app_music.c`):** Songs/Folders/Playlists (`.M3U`)/Recent/Now-Playing, `.WAV`/`.PCM`/`.M3U`, volume/seek/shuffle/repeat/EQ.
     - **Enhanced Authenticator (`app_auth.c`):** single shared 30s countdown timer & bar at top of screen + smaller `NEXT` code preview per entry.
     - **Fixes & Credits:** `@armevox` credits in boot screen and About section; fix `KEY_END` active-low polarity in `hal/keypad.c` so power menu no longer triggers after a single tap + any keypress.
6. **Logging & crash durability:** ✅ done 2026-12-20
   - Module log levels + ring buffer flushed to SD on clean shutdown and post-crash boot (with build ID + task name). ✅ (`loglevel` console command with per-tag overrides; the ring now lives in `.noinit` so lines survive a crash/reset; clean shutdown writes `LOG.TXT`, the boot after a crash writes `CRASH.TXT` with a `KOZO OS <hash> <date> reason= task=` header; host test `test-log`)

### Phase 2 — Persistent Record Store, Security & Phone Modes *(No Modem Needed)*
1. **Versioned record store (`services/store.h/.c`):** fixed-size records, CRC/magic, schema version byte, migration callback per version, single-file export/import backup to SD.
2. **Core apps on the record store:**
   - **Phonebook:** multi-number contacts, groups, favourites, T9 search, edit (future SIM import).
   - **Notes:** list, T9 edit, search.
   - **Calendar events:** event records, daily/weekly/monthly recurrence, reminder hook into Alarm service.
   - **Alarm upgrade:** keep repeat/snooze, verify RTC low-power wake, consider moving small alarm table to NOR (keep SD import/export).
   - **Home notifications:** notification list with counts + clear actions fed over the bus.
   - **Phone modes:** Offline, DND (sound rules for alarm/notifications), Connected; icon in status bar.
   - **Meditation:** interval bells + session log built on Countdown/Pomodoro code.
3. **Settings & security additions:**
   - **Lock code (PIN)** with retry limit + backoff (also protects Authenticator `/AUTH.TXT`!).
   - **Time zone offsets** (optional DST), date format setting, per-app sound selection, colour/pixel test, full factory reset (wipes settings + user records).
   - **First-run onboarding** (date/time, timezone, optional PIN).
   - **i18n prep:** ID-indexed string table + optional UTF-8 / extended glyphs via `gen_font.py` (including macron glyphs for `Kōzō OS`).
4. **Power & update safety:**
   - Enable off-charge boot flow + dead-battery screen; hunt real PMU charge-done bit.
   - Vote-based CPU governor (drop clock on idle once measured).
   - On-device SD update with CRC check + boot counter fallback (SRAM safe mode / known-good slot).
   - Structured framed request/response protocol over USB CDC (`service-desktop` analogue; MSC later).

### Phase 3 — Pending Hardware Bring-Up *(Parallel Track)*
1. **Audio DSP (`dsp=0/-1`, no music audio on HW):** WAV parser/resampler (`48→16 kHz`) and Music Player UI (`/MUSIC` + `/AUDIO` + `/SD`, seek, repeat/shuffle, Now-Playing) are implemented, **but no music plays on hardware yet** (system beeps work). Finish debugging DSP boot (`0x82207400 == 0x5555` / `0x83010800 == 0x44` / `audio_pcm.c`); add MP3/FLAC decoders later if RAM allows.
2. **FM Radio:** plug in headset antenna, transcribe stock seek/tune/RSSI helpers (`0x103CAE32`, `0x103CAF66`, `0x103CAEE2`, `0x103CAF4C`), verify audio routing through `audio_afe_enable()` + headset.
3. **Bluetooth:** `bt_patch_blob.h` is bundled in firmware and `firmware/bt/` holds `btstack_config.h` + `hci_transport_btif.c`. Remaining blocker: crack why BT core returns `acks=0 rxtot=0 sta=0060` even with stock `ALICE_2` power-cycle + `0xA01C0108` EFUSE trim (`reset`, `nozero`, `rxie`, `dma` all tested); then vendor Classic-only `refs/btstack/` and wire HCI → L2CAP/RFCOMM/HFP/A2DP + pairing + `@BT` persistence.
4. **Camera (`cam10`):** determine why `ID_A`/`ID_B` return `00` and why `I2C_STA0C` ignores ACK (`scanhw` 112/112 even with `CTRL08` bit 5); verify `MCLK`, `CMPDN`/`CMRST`, pinmux; then `hal/camera.c` + viewfinder.
5. **SD write smoke:** verify Delete / Rename / Save Log / `/ALARMS.TXT` / `/AUTH.TXT` / `Format SD` on a **spare** SD card.

### Phase 4 — Cellular / GSM / SIM Stack *(Largest Separate Project)*
MuditaOS's AT-command layer does **not** apply (MT6261 modem is on-chip):
1. **SIM ATR/APDU driver** (`SIM`/`SIM_2`) → SIM PIN, SIM lock, contact import.
2. **L1 / TDMA / DSP modem radio bring-up** → real signal strength & registration in status bar + Signal app.
3. **Connect existing `services/lapdm.c` L2** → RR / MM / CC / SMS state machines.
4. **Telephony UI (on Phase 1 bus + Phase 2 record store):** voice calls (dial/answer/hangup/DTMF/mute/speaker/popups), call log, threaded SMS (GSM 7-bit + UCS2), USSD/MMI, emergency/lock policy table.
*(Note: stock has no GPRS/TCP/IP/WAP tasks — packet data would be a separate effort.)*
