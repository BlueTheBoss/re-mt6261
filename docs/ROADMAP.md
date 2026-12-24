# Roadmap — re-mt6261 (`KOZO OS` / Lava A3)

Integrated plan combining the current firmware tree and verified hardware status with the **MuditaOS vs re-mt6261 gap analysis** (original analysis 2026-12-20; current-state pass 2026-12-23).

> **Hard constraints (MT6261):** 4,608 B FreeRTOS heap (`864 B` free right now), ~12 KB usable SYSRAM (`432 B` main SVC stack free), cooperative scheduler (`configUSE_PREEMPTION=0`), 4 MB PSRAM (`~2.1 MB` free in `.psram_bss`), 4 MB Winbond W25Q32JV NOR (`0x1FC000–0x200000` writable pool below PSL lock at `0x200000`).
>
> **License rule:** MuditaOS is GPLv3. Reimplement architectural ideas only — **never copy MuditaOS source code**.

---

## Verified Baseline (Already Done)

- **Boot & fault handling:** separate ARM mode stacks, fault capture, `.noinit` crash record + `prev_crash_info()`, post-reset `ui_panic_show()`, cold-battery boot, watchdog heartbeat.
- **Storage:** NOR erase/program & A/B CRC32 settings persistence **HW-proven** (`0x1FC000–0x200000`, `nortest match=1`, `seq=6→7`). SD FAT32 + PIO reads and writes. GDMA ch2 passed single-sector probes and remains available through the diagnostic command.
- **Stack & tooling:** `sd_dir_walk` (`−160 B`), `audio_wav_scan` (`−80 B`), and `usb_handle_line_v2` (`−216 B`) moved to `.psram_bss` (`USB hwm 21w → 75w`). Host UI simulator, 13 host tests (`test-*`), `check_layers.py`, `lava_flasher.py`, and `lava_dbg.py`.
- **UI & apps (19):** 20 themes, diff-suppressed flush, T9 + symbol picker, lock screen, battery gauge, Home next-alarm fallback, Auth `/AUTH.TXT` plaintext warning. *(TOTP Authenticator has no MuditaOS counterpart.)*
- **Current tool/UI deltas:** the flasher TUI includes USB self-update and a live version/PCM probe; `lava_dbg.py` supports CDC and direct bulk USB. Quick Settings skips NOR writes unless a persistent value changed. Crash-record navigation is exposed in Settings, and the About screen reports crash-record state and retained log count. The simulator covers the Date Fmt click path and Quick Settings save/no-save behavior.

## Next priority — SD disappears after opening Reader

The handset symptom still needs a trace. In the current build, Reader scans on entry and redraws its list from memory. A failed sector read leaves the mount flag set. A list that changes to **NO SD CARD** while idle therefore warrants checking who cleared the mount flag. Files can also display **EMPTY** after a failed directory read.

### 1. Capture the first failure

Use USB Serial mode. Run these checks once before opening Reader, then again as soon as the list disappears, before Retry or reboot. Stay on the list to avoid bookmark saves. The commands only inspect state and read data.

```sh
python3 lava_dbg.py sd info
python3 lava_dbg.py log --tail 64
python3 lava_dbg.py sd read 0
```

Record the exact screen message. Capture logs first because the live sector read can trigger recovery. Check for 512 bytes and compare the checksum with the baseline. `sd ls` prints the cached root listing. A successful sector-zero read alone cannot establish that the directory is readable.

Add the media generation, last reset caller, clock divider, first failing sector and error, and retry outcome to `sd info`. Keep the first failure in RAM through Retry. Capture controller status already read by the driver to avoid clearing flags with extra register reads.

| Observation | Next check |
| --- | --- |
| Mount cleared and generation advanced | Trace the caller of `sd_boot_reset()` and the stage where initialization failed. |
| Mount cleared without a generation change while idle | Check for unexpected writes around `g_sd` and measure UI task stack headroom. |
| Mounted but live reads fail | Repeat with PIO fixed at divider 32. Compare command, FIFO, and data errors with the normal clock selection. |
| Mounted and sector zero reads correctly | Read the failing directory or FAT sector and trace the Reader scan result and scene transitions. |

### 2. Protect files during recovery

- Make FAT traversal distinguish end of chain, invalid clusters, and I/O errors. Stop directory extension and chain changes on failed traversal. Check every allocation link and both FAT writes. Invalidate the cache and block further writes if the copies may disagree.
- Surface directory errors in Files and use a shared, bounded Retry flow. Rescan first, remount once if needed, and report busy during a copy or USB export. Discard stale directory entries, open clusters, and pending bookmark saves on media generation changes.
- Scan the root once for documents and the three Reader folders. Apply the document limit after filtering so a book after the first 16 unrelated entries can appear.

### 3. Verify before closing

- In the in-memory FAT tests, inject a failed chain lookup in a full directory and failures on each FAT write. Require no successful operation on an error, no severed existing directory chain, and no writes after an uncertain mirror update.
- In the simulator, cover Files read errors, Retry during export and copy, remount while a book is open, and a document beyond entry 16.
- On the handset, repeat Reader → idle → Files 20 times, then check read-only USB export and return to Files. Require consistent listings, no unexplained mount changes, and recovery from a transient fault without reboot. Test bookmark writes and interrupted copies on a disposable FAT32 image or spare card only.

## Key Adaptation vs. MuditaOS

MuditaOS gives every `Service` its own thread with C++ heap messages and SQLite. **That does not fit MT6261.**

- **No service-per-thread:** only `864 B` FreeRTOS heap remains across 4 tasks (`HB`/`BAT`/`UI`/`USB`). Use a **static service table dispatched cooperatively** on the existing scheduler (zero new task stacks) with a **static message pool in `.psram_bss`**.
- **No SQLite / STL / `shared_ptr`:** use a fixed-size, versioned binary record store (schema version + migration hook per version) backed by SD (large datasets) or NOR (small config/indexes).
- **No AT-command cellular layer / E Ink / RT1051 power code / Mudita Center protocol / GPLv3 code.**

---

## Phased Plan

### Phase 0 — Zero-Risk Tooling & Hygiene (No HW Blocker) ✅ done 2026-12-20
- ✅ `make -C firmware check` runs `check_layers.py` and all 13 host tests (explicit list so skipped tests fail loudly).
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
4. **Popup / notification queue & reusable widgets:** ✅ done (2026-12-22)
   - Priority popup queue (`services/popup.h/.c`) with per-state filter (locked, charging, DND, in-call).
   - Reusable C widgets (`services/widgets.h/.c`: `list_view`, `value_row`, `check_row`, `progress_bar`, `text_field`).
   - Shell wiring (2026-12-22): `popup_tick`/`popup_draw` in the UI tick/overlay stack with state flags from lock/charger/silent+phone-mode; pushes on charger edge, ≤10% low-battery crossing, alarm fire. Widgets adopted by the Phase 2 apps.
5. **App / scene split & Phase 1 UI/App Overhaul:** ✅ done (2026-12-22; split continues incrementally — Home/Settings/chrome stay in the shell by design)
   - Define `scene_t { enter, leave, draw, key }` + app manifest table; split `ui_shell.c` incrementally.
   - ✅ Contract + registry (`services/scene.h/.c`), shell internals seam (`services/ui_internal.h`), app manifest (`apps/apps.c`), Advanced Scientific Calculator (`apps/app_calc.c` + `services/sci_math.c`, host-tested via `test-sci-math`: trig/hyperbolic/log/roots/factorial/constants/history/base converter), and unified `KEY_RSK`/`KEY_END` modular softkey/back navigation.
   - 🔄 **Expanded Phase 1 App & UX Overhaul (2026-12-22):**
     - **New Homescreen:** cleaner layout, quick stats/next-alarm/music-pill, quick-launch shortcuts.
     - **Categorized Settings:** group Settings into clean categories (`DISPLAY`, `SOUND`, `SYSTEM`, `STORAGE`, `DEVICE`).
     - **Replace/Remove Signal app:** replace dummy Signal screen with a useful **System Monitor** (`app_sysmon.c`: CPU/Heap/Stack/Battery/HW/SD/NOR).
     - **All-in-One Clock app (`app_clock.c`):** World Clock (IST, UTC, London, NY, Dubai, Tokyo, Sydney), Alarm, Stopwatch (laps), Countdown Timer, and Pomodoro in one tabbed hub.
     - **All-in-One Games Hub (`app_games.c`):** Snake, Simon, and 2048 with Easy/Normal/Hard difficulty, audio SFX/soundtracks, and persistent high scores (`/GAMES.DAT`).
     - **Calendar with Indian Holidays (`app_calendar.c`):** month grid, leap-year math, fixed & 2025–2027 Indian festival/national holidays, jump-to-today.
     - **Better Files (`app_files.c`):** breadcrumbs, SD space badge, sort/filter, type routing, Hex & Text viewers, file and folder rename, file deletion, and safe empty-folder deletion.
     - **Enhanced Reader (`app_reader.c`):** `.TXT`/`.MD`/`.CSV`/`.LOG` word-wrap, font size toggle, auto-scroll, progress bar, persistent bookmarks (`/READBM.DAT`).
     - **Enhanced Photos (`app_photos.c`):** cached `.psram_bss` decode, 1:1/2x zoom & pan, 3s slideshow, multi-frame GIF, EXIF/info card.
     - **iPod-inspired Music app (`app_music.c`):** Songs/Folders/Playlists (`.M3U`)/Recent/Now-Playing, `.WAV`/`.PCM`/`.M3U`, volume/seek/shuffle/repeat/EQ.
     - **Enhanced Authenticator (`app_auth.c`):** single shared 30s countdown timer & bar at top of screen + smaller `NEXT` code preview per entry.
     - **Fixes & Credits:** `@armevox` credits in boot screen and About section; fix `KEY_END` active-low polarity in `hal/keypad.c` so power menu no longer triggers after a single tap + any keypress.
6. **Logging & crash durability:** ✅ done 2026-12-20
   - Module log levels + ring buffer flushed to SD on clean shutdown and post-crash boot (with build ID + task name). ✅ (`loglevel` console command with per-tag overrides; the ring now lives in `.noinit` so lines survive a crash/reset; clean shutdown writes `LOG.TXT`, the boot after a crash writes `CRASH.TXT` with a `KOZO OS <hash> <date> reason= task=` header; host test `test-log`)

### Phase 2 — Persistent Record Store, Security & Phone Modes *(No Modem Needed)* ✅ finalized (2026-12-23)
1. **Versioned record store (`services/store.h/.c`):** fixed 44 B records (96 max), body CRC32, and a migration hook. Firmware loads after mounting SD. Saves alternate between `/STORE.DAT` and `/STORE.BAK`, using a generation and checksum to select the latest complete copy. A legacy single-file store loads when present. Keep both files together when backing up or restoring a current store. The simulator exercises boot and interrupted-write recovery. Device verification is pending.
2. **Core apps on the record store:** ✅
   - **Phonebook** (`apps/app_phonebook.c`): list, detail, favourite toggle, add (T9 name + number), delete w/ confirm, `#` substring search. (One number per contact; groups/SIM import deferred.)
   - **Notes** (`apps/app_notes.c`): list, wrapped body view, add/edit (replace-by-id), delete w/ confirm.
   - **Calendar events** (`apps/app_calendar.c`, `SCENE_CALEVT`): sorted list, NEXT-30D filter, add via field setters + title entry, delete w/ confirm; repeat once/daily/weekly/yearly. Calendar reminders now enqueue high-priority popups at the event minute.
   - **Alarm upgrade:** repeat/snooze pre-existing; RTC low-power wake **HW-deferred**; alarm table stays on SD (NOR move not done).
   - **Home notifications:** popup queue (Phase 1 item 4) is the notification surface; a persistent notification-center list is **not** built.
   - **Phone modes:** ✅ cfg `phone_mode` (NORMAL/OFFLINE/DND, Settings › SYSTEM), status-bar indicator, DND gates popups (with silent flag). (No modem exists yet, so OFFLINE is currently indicator-only.)
   - **Meditation** (`apps/app_meditation.c`): duration picker, countdown, cancel, SESSION log records + totals on the pick screen.
3. **Settings & security additions:**
   - **Lock code (PIN):** ✅ cfg v2 `pin_enabled`/`pin_hash` (FNV-1a-16 over `"LAVA"`+4 digits, never stored in plaintext), Settings › Lock PIN set/clear flow, lock-screen digit entry with dots + shake-on-mismatch, STAR-hold unlock retained. Three consecutive failures now pause PIN input with progressive 30–300 s delays during the current boot. `/AUTH.TXT` itself is still plaintext on SD.
   - **Settings format v2:** ✅ `SYS_CFG_VERSION` 2 with v1→v2 migration on load (`cfg_migrate_v1`, migrated devices get `onboarded=1`); new fields phone_mode/date_fmt/onboarded/pin. **Timezone** (RTC_SPAR0) pre-existing; **date format** DMY/MDY ✅ (Home applies it); per-app sound selection ✗ deferred; colour/pixel test = existing Diagnostics/LAB screens (partial); **factory reset** ✅ extended to wipe the record store too.
   - **First-run onboarding:** ✅ minimal — fresh configs boot into Settings with a FIRST SETUP toast; SYSTEM › Finish Setup persists `onboarded=1`.
   - **i18n prep:** intentionally deferred to localization work; no user-facing locale feature is claimed in Phase 2.
4. **Power & update safety:** off-charge boot flow is pre-existing; RTC wake and CPU governor require dedicated hardware power-cycle/idle measurements and remain platform work. On-device firmware update ✅ (USB self-update: upload → NOR slot rewrite → verify → reset, HW-verified; see HW_PROBES P15) and freeze auto-reboot ✅ (tick-ISR detector → WDT_SWRST, HW-verified; P16). The current line protocol has command framing and acknowledgements; a binary framed transport is deferred to USB tooling work.

**Phase 2 verification:** local checks cover the no-modem user-facing features. The record-store boot and interrupted-write changes still need device verification. Items requiring a SIM, cryptographic vault design, low-power wake measurements, DSP audio, locale product work, or new USB tooling are explicitly outside this phase. The Files app can browse both record-store copies.

**cfg v2 migration note:** existing devices' v1 NOR slots migrate in RAM and are rewritten as v2 on the next settings save; verify `settings` persistence + PIN lock/unlock on hardware in the final pass.

### Phase 3 — Pending Hardware Bring-Up *(Parallel Track)*
1. **Audio DSP (`dsp=0/-1`, no music audio on HW):** WAV parser/resampler (`48→16 kHz`) and Music Player UI (`/MUSIC` + `/AUDIO` + `/SD`, seek, repeat/shuffle, Now-Playing) are implemented, **but no music plays on hardware yet** (system beeps work). The DSP core is now identified as **ADSP-21xx-compatible** (`tools/adsp_dasm.py`), the AP↔DSP mailbox protocol is decoded and our driver is stock-complete (`audstart`/`audstop`, FLEXI ctrl `0x82207CC8 |= 5`), and all stock DSP modules are loadable (5/7/25/0x1771/0x18/0xFF) - but the DSP firmware never leaves `PCM_CTRL = INIT`. Remaining gate is inside the DSP firmware. Add MP3/FLAC decoders later if RAM allows.
2. **FM Radio:** ✅ **tuner HW-verified 2026-12-23** (headset antenna in): tune word `reg65 = (freq-640)<<1`, ramp-down `reg63 bit8` + ack `reg69`, TUNE `reg63 bit0` / SEEK bit1, poll `reg69 bit0`, channel `reg6F[13:4]` (`freq = 640 + chan/2`), RSSI `reg6C[9:0]` - tuned 100.0 and 89.1 MHz read back exactly. Remaining: FM audio routing to speaker/headset (shares the DSP PCM path), plus porting tune/seek into `fm.c` commands.
3. **Bluetooth:** `bt_patch_blob.h` is bundled in firmware and `firmware/bt/` holds `btstack_config.h` + `hci_transport_btif.c`. Remaining blocker: crack why BT core returns `acks=0 rxtot=0 sta=0060` even with stock `ALICE_2` power-cycle + `0xA01C0108` EFUSE trim (`reset`, `nozero`, `rxie`, `dma` all tested); then vendor Classic-only `refs/btstack/` and wire HCI → L2CAP/RFCOMM/HFP/A2DP + pairing + `@BT` persistence.
4. **Camera (`cam10`):** determine why `ID_A`/`ID_B` return `00` and why `I2C_STA0C` ignores ACK (`scanhw` 112/112 even with `CTRL08` bit 5); verify `MCLK`, `CMPDN`/`CMRST`, pinmux; then `hal/camera.c` + viewfinder.
5. **SD writes:** user confirms file writes work on the connected card. The card is not a spare; do not run destructive `sdwtest` or Format SD probes on it. Delete / Rename / Save Log / `/ALARMS.TXT` / `/AUTH.TXT` remain available for normal use. Format SD remains unverified in this pass.

### Phase 4 — Cellular / GSM / SIM Stack *(Largest Separate Project)*
MuditaOS's AT-command layer does **not** apply (MT6261 modem is on-chip):
1. **SIM ATR/APDU driver** (`SIM`/`SIM_2`) → SIM PIN, SIM lock, contact import.
2. **L1 / TDMA / DSP modem radio bring-up** → real signal strength & registration in status bar + Signal app. (TDMA unit started on HW 2026-12-23: `0x83000018=1` clock enable, GSM frame geometry `wrap=4999/event=4939`.)
3. **Connect existing `services/lapdm.c` L2** → RR / MM / CC / SMS state machines.
4. **Telephony UI (on Phase 1 bus + Phase 2 record store):** voice calls (dial/answer/hangup/DTMF/mute/speaker/popups), call log, threaded SMS (GSM 7-bit + UCS2), USSD/MMI, emergency/lock policy table.
*(Note: stock has no GPRS/TCP/IP/WAP tasks — packet data would be a separate effort.)*

### Phase 5 — 2G Internet / GPRS Data *(After Phase 4 registers; packet data rides on the same L1/RR)*
Internet over 2G = GPRS attach + PDP context + an IP stack on top of the Phase 4 radio stack. Each step below is only worth starting once the previous one is verified on hardware.
1. **Capability audit first (no HW):** confirm what the stock images actually ship. Search `dump.bin`, ALICE_2 and secmain for GPRS SM/LLC/RLC, SNDCP, PPP, TCP/IP and WAP tasks, strings and state machines (Phase 4's closing note says none are present). If that holds, steps 3–5 are a modem-protocol implementation rather than integration, and this phase must be re-scoped with that cost on the table before any code is written.
2. **SIM data + APN config:** read the SIM's PDP/APN records through the Phase 4 SIM driver; store APN/user/password in the Phase 2 record store; Settings › Network UI to edit them.
3. **GPRS attach (GMM):** attach request, routing-area update and P-TMSI persistence over the Phase 4 RR path; signal/registration status extended in the status bar.
4. **PDP activation (SM):** activate the configured context, capture the assigned IP address, DNS servers and MTU from the network.
5. **Data plane:** LLC → RLC/MAC → L1 block scheduling on the on-chip modem (SNDCP transparent mode, no compression); confirm with a data echo before any IP work.
6. **TCP/IP stack:** minimal IPv4/ICMP/UDP/TCP + DNS resolver (or vendored lwIP if PSRAM budget allows), exposed as an `inet` service on the Phase 1 bus.
7. **First consumers:** NTP time sync (replaces the USB `timesync` dependency), an HTTP GET app (Files › Download), and ping/traceroute rows in Diagnostics.
8. **Verification ladder (console probes like `auddsp`/`sdwtest`):** registered → attached → PDP up → ping a public IP → DNS resolve → HTTP 200 → NTP offset < 1 s. Each stage gets its own probe command so a failure is localized, not guessed.
