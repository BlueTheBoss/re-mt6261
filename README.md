# Lava A3 (`MT6261`) Bare-Metal Firmware & Reverse Engineering

Experimental bare-metal OS (`BareOS`), FreeRTOS port, HAL drivers, USB debug tooling, host simulator, and reverse-engineering documentation for the **Lava A3** feature phone (`MediaTek MT6261`).

> **Warning:** Flashing modified images carries brick/bootloop risk. **Never** overwrite stock bootloaders (`0x000000–0x00A000`) or FTL/NVRAM/calibration (`0x2B5000–0x300000`), always keep a verified 4 MB backup (`dump.bin`), and test SRAM builds (`fw_ram.bin` via `[2]` in `lava_flasher.py`) before touching SPI NOR flash.

---

## Hardware & Memory Map Summary

| Property | Observed Value |
|---|---|
| SoC | MediaTek `MT6261` (`HW = 6261:8000`, `SW = CB01:0001`, BROM `0x05`) |
| CPU / Clocks | ARM7EJ-S (`-march=armv5te`), 26 MHz XTAL, MPLL `o0..o4` (~260 MHz max) |
| USB BROM ID | `0E8D:0003` (hold `0` or `*` while plugging powered-off phone) |
| SPI NOR Flash | Winbond `0xEF7016` (4 MB / 32 Mbit, XIP at `0x10000000`) |
| Display | `ST7735S` (`0x89F0`) / `GC9106` (`0x9108`) 128×160 RGB565, SIF `0xA0450F80/0F90`, ISINK0–2 backlight |
| Custom XIP Slot | `0x00A000–0x1FC000` (unsigned `sig=0` GFH slot; `EXT_BOOTLOADER` jumps to `0x1000A5B0` with no hash check; `0x1FC000–0x200000` reserved for NOR settings pool below Winbond PSL lock) |
| SRAM / PSRAM | SYSRAM `0x70000000–0x7000B000` (`52 KB` ceiling); 4 MB PSRAM at `0x00000000` when `EMI_REMAP=3` |
| Stock Firmware Build | `ZB1803_INDIA_PCB01_GSM_MT6261_S00.LAVA_A3_032_024_V3.0_M017_20191107_ENG_IN.BIN` |
| Stock HW Tag | `LAVA61M_2432_11C_HW` (`2019/11/07`) |

---

## Build, Verify & Flash Workflow

All firmware builds run cleanly under `arm-none-eabi-gcc` (`-Wall -Wextra -flto`) with zero code warnings and strict boundary enforcement (`boot/hal/kernel/services/apps`):

```sh
# 1. Layer boundary check + default firmware targets (fw_ram.bin + fw_flash_gfh.bin)
make -C firmware clean all

# 2. All optional firmware variants
make -C firmware build/fw_ram_sched.bin build/fw_superloop_gfh.bin build/fw_dump_gfh.bin

# 2b. Host-side tests (no device): LFN assembler, A/B settings slots,
#     FTL/FAT12 reader against the real dump.bin
make -C firmware test-lfn test-cfg test-ftl

# 2c. One gate for CI/local: layer check + all host tests (same as CI)
make -C firmware check

# 3. Host UI simulator (compiles UI C sources + renders the full scenario set, incl. Alarm/Authenticator/Pomodoro shots, & contact sheet)
make -C simulator clean run

# 4. Interactive flasher TUI (build, RAM boot, backup/restore, flash, USB self-update & probes)
python3 lava_flasher.py

# 5. Live USB v2 debug console (after booting custom firmware)
python3 lava_dbg.py diag
python3 lava_dbg.py timesync          # sync date, time, and UTC offset
python3 lava_dbg.py sync-watch        # auto-sync whenever USB connects
python3 lava_dbg.py sd put file.json PROTON.JSON

# 6. Scripted state checks / live config (v2 console; `raw` sends any line)
python3 lava_dbg.py raw uidump        # scene stack + focused row + visible labels
python3 lava_dbg.py raw set theme 3   # clamped, persisted, applied over the bus
python3 lava_dbg.py raw get theme
```

The TUI provides `[8]` for self-update from running custom firmware and `[9]`
for a live firmware-version check plus a short PCM sine probe. `lava_dbg.py`
prefers `/dev/ttyACM*` and falls back to the MT6261 bulk USB console when the
CDC tty is unavailable. Quick Settings applies brightness, volume, silent,
torch, lock, and USB controls immediately, then writes NOR configuration only
when a persistent setting actually changed.

| Build Artifact | Target / Purpose |
|---|---|
| `firmware/build/fw_flash_gfh.bin` | **Main XIP image** (`FreeRTOS` scheduler ON + UI shell + all HAL & v2 probes) |
| `firmware/build/fw_superloop_gfh.bin` | Pre-scheduler superloop XIP fallback (`!ENABLE_SCHEDULER`) |
| `firmware/build/fw_ram.bin` | 10 KB SYSRAM bring-up image (`0x70008800`) for risk-free SRAM testing |
| `firmware/build/fw_ram_sched.bin` | 10 KB SYSRAM FreeRTOS scheduler test image (`RAM_SCHED_TEST`) |
| `firmware/build/fw_dump_gfh.bin` | Legacy one-shot PSRAM dump payload |

---

To copy files from the phone over USB, select **Settings → Power → USB Mode → Mass Storage**.
The mounted FAT32 SD card is exported read-only, and phone-side SD writes pause
until you leave this mode. Select **CDC** to use the debug console again.

In **Files → Options**, select **Copy**, browse to the destination folder, then
select **Paste**. Use **New Folder** to create a directory. New names support 8.3
format, and paste keeps existing files intact.


## What Is Fixed & Working

### Boot, Linker & Fault Handling (`firmware/boot/`)
- **Disjoint ARM mode stacks & headroom assertions:** Separated `IRQ`, `ABT`, `UND`, and `SVC` stacks cleanly in both `ram.ld` and `flash.ld`, discarded `.ARM.exidx*`/`.ARM.extab*`, fixed unsigned-underflow `ASSERT` math, and switched SVC stack initialization and watermark bounds to `_stack_svc_top`.
- **Safe fault capture & boot diagnostics:** Reserved stack space before pushing fault frames in `fault_entry`, classified fault types via `CPSR` instead of `SPSR`, expanded flash slot limit (`0x2A6000` in `mk_gfh.py` / `0x002A5A50` in `flash.ld`), and exited USBDL mode in `dump_main.c`.
- **Cold battery boot:** Full MT6261 PMU/RTC power-hold tail (`26 MHz` clock un-gate, `BBPU |= 0x430C` + `WRTGR`, `RTC_PDN1[3:1]` clear, `POWERKEY1/2`, `OSC32CON`, `STRUP_CON0/CON2`, `PMIC_CTRL9`) verified on hardware; USB boot wait no longer stalls repeatedly on dumb wall chargers.

### FreeRTOS Kernel & Port (`firmware/kernel/`)
- **Interrupt & critical-section safety:** Fixed `portENTER_CRITICAL()` to mask IRQ before inspecting `ulCriticalNesting`, fixed ARM `portClearInterruptMask()` / `hal_irq_restore()` to touch only CPSR bit 7 (`I`), bumped heap to `4608` bytes with overflow guards, ascending coalescing in `vPortFree()`, and 32-bit aligned `memcpy`/`memset` in `mem.S`.
- **Deterministic scheduler & sync primitives:** Aligned initial task stacks to 8 bytes (16 words), enforced FIFO wait-list order and higher-priority wake signaling (`sem_wake_one()`), eliminated semaphore/queue sleep TOCTOU races (`sem_block_current_locked()`), added overdue yield in `vTaskDelayUntil()`, initialized `last_wake` across all tasks, fed `wdt_kick()` in `vHeartbeatTask`, and validated watchdog `.noinit` magic.

### HAL Drivers (`firmware/hal/`)
- **USB CDC (`usb_serial.c`):** Monotonic 32-bit wrapping `gpt4_now_ms()`, RX ring buffer with line reset recovery, ZLP termination on exact 64-byte IN transfers, EP0 `SENTSTALL`/`SENDSTALL`/ZLP fixes, and GPT4 timeouts under IRQ locks.
- **IRQ controller (`irq.c`):** Fixed `swi_handler` return, masked unhandled IRQ sources to prevent level-triggered storms, acknowledged `LCD_INTSTAT`, removed blocking USB waits from `usb_isr()`, locked event queues, and decoupled `hal/irq.c` from FreeRTOS headers.
- **Display & UI (`lcd.c`, `ui_core.c`, `ui_input.c`, `ui_power.c`, `ui_shell.c`):** `ST7735S`/`GC9106` panel init, `lcd_read_reg()` CS pacing (`sif_wait_ticks = 15` on ST7735S), ISINK0–2 backlight clamping (`0..7`), `64`-row `lcd_set_window()` PIO flush (`5 ms` UI task tick, `12 ms` frame gate, `140 ms`/`180 ms` glide/slide animations). UI overhaul implemented in firmware (preview/verify with the PC simulator shots in `simulator/out/`): H3 giant-date Home (TRACK/TIMER/TORCH rows, APPS centre softkey, MORE opens the quick sheet), S4 boot-log startup, status bar without wordmark, 20 themes with Mono Ice default (`SCENE_THEME`), 12-hour clock by default (24H opt-in in Settings › CLOCK), crisp `5x7` MICRO, `6x9` BODY (`adv=7`), and native `14x22` HERO fonts, reorderable App List (`MOVE` → `/SD/APPORD.TXT`), full-featured Music Player (`/MUSIC` + `/AUDIO` + `/SD` scan, seek, repeat/shuffle, Now-Playing view), plus Alarm / Authenticator (TOTP with `AUTH.TXT` + Proton JSON export, `*` Move Mode, `RTC_SPAR0` UTC offset) / Pomodoro apps; `5 s` `KEY_END` power menu hold, `15/16` VBAT EMA + `10 s` slew-rate limiter, and `.psram_bss` image/crypto buffers.
- **SD / MSDC0 (`sd.c`):** Verified PIO FAT32 mount and sector reads (`div=32`, 4-slot MBR parsing, SDHC `CMD16` skip, unaligned `buf512`, GPT4 timeouts); fixed missing `CLKGATE_CTL1_DMA` un-gate and SDHC handling in `sd_read_sector_dma_ex()` (`sddma` verification command); added FAT chain-walking range reads for Files subdirectory browsing, whole-file HEX paging, and sliding 4 KiB Reader windows. The owner confirms SD file writes work. Files supports file/folder rename, file deletion, and safe deletion of empty folders; Settings still offers Format SD. Do not run destructive card probes or format on the owner's non-spare card. The write path uses CMD24 PIO and FAT/directory updates; see [P11](docs/HW_PROBES.md) for historical bring-up details.
- **Bluetooth (`btif.c`, `bt_patch_blob.h`, `firmware/bt/`):** Bundled the 29 KB patch (`bt_patch_blob.h`) directly into the firmware, added `btif_rx_pump()`, cumulative `rxtot` counter, per-chunk ACK wait in `bt_patch_download()`, stock `ALICE_2` power-cycle reset + `0xA01C0108` EFUSE trim (`0xA0010214 = 0x7C`), extracted stock 47-byte `LID79 (MP33_004)` defaults (`bt_lid79_build_params()`), added `firmware/bt/` BTstack glue (`btstack_config.h`, `hci_transport_btif.c`, `hal_cpu.c`, `hal_time_ms.h`), and exposed `btpatch [pump|down|seq|rxie|dma|reset|nozero]`.
- **FM Radio (`fm.c`):** Transcribed the stock 31-entry init table and both CTRL tune streams, and corrected power to the VCAMA LDO (DCL id8, `0xA0700130`) with the stock power/reset/clock order (RE2); `fmprobe` reads back the expected finals and reg62 health. **Tuner HW-verified 2026-12-23**: with the MT6261FM driver semantics (`reg63` bit0=TUNE/bit1=SEEK, poll `reg69` bit0, channel `reg6F[13:4]`, RSSI `reg6C[9:0]`, ramp-down before retunes) the receiver tunes exactly (100.0 MHz -> `6F=2D01`, 89.1 -> `1F61`) and reports RSSI. FM audio routing to the speaker is the remaining piece (shares the DSP/AFE path).
- **Camera / HW I²C (`i2c.c`, `main.c`):** Fixed clock gate/GPT4 timeouts in `i2c_hw_*`, added `i2c_hw_probe_txrx()` and `cam10` (`probe_camera_cam10()`) with back-to-back `+0x0C` waveform sampling across slave `0x80`/`0x82`/`no_start` controls, and restored GPIO43/44 after scans so `LSRSTB` stays intact.
- **Audio & FTL (`audio.c`, `audio_pcm.c`, `nor.c`, `lapdm.c`, `log.c`):** Fixed PMU speaker amp EN-before-CON7 ordering and beep durations; transcribed `secmain.bin` AFE digital/DAC registers and recovered DSP audio DM init tables. Playback now requests DSP start after route/ring setup, but hardware remains at INIT with no published ring geometry and no music sound. `audio_beep()` is the fallback. The read-only FTL/FAT12 reader (`nor_ftl_read_file()`) is host-verified; NOR-backed settings persistence is separate and hardware-proven. LAPDm `REJ`/`DISC`/`UA`/`DM` handling and IRQ-safe `os_log` are implemented.

### RE Milestones & Corrections Consolidated
- **Sec-main & ALICE_2 fully decompressed statically:** `secmain.bin` (`1,470,428 B`) and `alice2_decomp_translated.bin` (`1,571,040 B`) plus `DCMGBODY` (5/5), `Island A` (15/15), and `Island B` (60/60) were reconstructed offline (the `ALICE_2` translated image at `0x1024C800` is the sec-main preset dict, superseding the old PSRAM HW capture path).
- **GPRS/TCP/IP & Vibrator closed:** Only 41/108 MAUI tasks exist in stock (`GPRS`/`TCPIP`/`WAP`/`PPP` are uninstantiated; `COMP128`/AES live on the SIM); hardware testing confirmed **no vibrator motor is populated** (VIBR LDO works electrically only) and **headset detect uses GPIO52** (`DIN1` bit 20).

---

## What Is Left for the Device

### 1. On-Device Hardware Probe Results (2026-12-20, `fw_flash_gfh.bin`)
Verified live via `python3 lava_dbg.py`:
- **`sfiprobe` / `nortest` (PASS):** `ID=EF7016`, `SR=94 SR2=03 SR3=60`, `RD="SF_B"`, `MAC=00010000`, `M3=00007000`. Winbond `SR1=0x94` + `SR2=0x03` (`SRP0=1, SRP1=1, BP2:0=101`) is **Power-Supply Lock-Down (PSL)** locking `0x200000–0x3FFFFF`. Relocating `NOR_POOL_OFF` to `0x1FC000–0x200000`, moving `nor_sector_erase`/`nor_program`/`nor_sr_volatile_unlock` into `.psram_text`, and capping writes to `SFI_PROG_CHUNK=64u` (`68 B` per `0x02` cmd) achieved **`nortest` `match=1`** at `0x1FF000`, and real settings A/B persistence was confirmed on device (`0x1FC000` `seq=7`, `0x1FD000` `seq=6`, CRC32 valid).
- **`tasks` / `stack` / `heap` (PASS, tight USB stack):** after moving `sd_dir_walk` (`−160 B`) and `audio_dir` (`−80 B`) to `.psram_bss`, `audwav list` no longer crashes; `UI` peaks at `320w` (`64w` free of `384w`), `USB` peaks at `235w` (`21w` free of `256w` — **84 B spare**), `STACK free=432 used=808`, `HEAP total=4608 free=864 used=3744 walkok=1 fails=0`.
- **`cam10` / `scanhw` (I2C polling PASS, sensor pending):** `I2C_STA0C` bit 0 (`TRANSAC_COMP`) is DONE (`rc=0` on started transfers, `rc=-1` on `NOSTART`), `m3=11111111 m5=11111111` (masked cleanly). `ID_A`/`ID_B` both return `f0=00 f1=00`, and `scanhw 0/1 ack` (`I2C_CTRL08` bit 5 set) still reports all 112 addresses.
- **`fmprobe` (FSPI alive, tuner works):** `FM init=1 hs=1`, `r62=6261` (`HEALTHY`), `FMFINALS pass=11/19`. Registers `0x60..0xFF` match except `r60=008F`/`r70=0000`; `r21` reads `0000` (write-only regs). Tuning verified by hand: `reg65` tune word + `reg63` bit0 after a ramp-down; channel/RSSI read back from `0x6F`/`0x6C`.
- **`btpatch` / `btnvr` (pending):** `BTNVR rc=-2` (matches RE2: `MP33_004` absent). `btpatch` with stock `ALICE_2` power-cycle + `0xA01C0108` EFUSE trim (`pdn0=00005D7E pdn2=0000F090 topsm=00002244 clk214=0000007C`) across default, `rxie`, `dma` (`rx_rem=448`), `reset` (`0x0C03`), and `nozero` still returns `acks=0 rxtot=0 sta=0060`.
- **`audafe 1` / `0` (PASS):** DAC/AFE bits toggle cleanly (`dac=0C3C` ↔ `0C30`, `vmcu=003C/0028` ↔ `003C/0000`).
- **`sddma` (PASS — promoted!) / `panel`:** SD GDMA ch2 (`ctrl=0x0004001A`) passed the single-sector `sddma` probe. Normal filesystem reads use PIO, with one retry at a conservative clock after a transfer failure. Reader offers **Retry** after an SD read error. `PANEL id=13C0 gpio47=0 dma_to=0`.

### 2. Unimplemented / Remaining Firmware Subsystems
- **SPI NOR Erase / Program & settings persistence (`hal/nor.c`, `ui_power.c`):** **HW-PROVEN (`nortest match=1` on 2026-12-20).** Three root causes fixed: (1) `sfi_go()` cleared `MAC_SIO_SEL` bit 4 (single-SPI mode matching the BROM DA) and always unmasks AHB ch2 on timeout; (2) `nor_sector_erase()`, `nor_program()`, and `nor_sr_volatile_unlock()` run wholly from `.psram_text` so no XIP flash fetch/veneer executes during `WIP=1`; (3) `NOR_POOL_OFF` relocated from PSL-locked `0x2B0000` to `0x1FC000–0x200000` (16 KB below `0x200000`) and `nor_program()` chunked to `SFI_PROG_CHUNK=64u` (`68 B` per `0x02` cmd, fitting MT6261 GPRAM / 8-bit `MAC_OUTL`). Override read-only with `make NOR_WRITE=0`. (Alarm/Authenticator SD `.TXT` persistence is separate SD text I/O.)
- **Settings write safety:** `sys_cfg_save()` appends CRC-protected records in the first two 4 KB sectors of the NOR settings pool. Ordinary changes program one 40-byte record without a sector erase; after a journal fills, rotation preserves the latest valid record while reclaiming the other sector. Startup skips torn records and chooses the newest wrap-safe sequence. The append journal has been exercised in the simulator. The earlier A/B write path was verified on the handset.
- **Bluetooth Host Stack (`firmware/bt/`):** Patch payload (`bt_patch_blob.h`) is already bundled in firmware; vendoring Classic-only BTstack from `refs/btstack/` and wiring L2CAP/RFCOMM/HFP/A2DP/pairing/`@BT` persistence are blocked on resolving the BT core `acks=0` hardware response.
- **FM Tuning & Audio Routing:** the tune/seek/RSSI procedure is HW-proven (see P13 in `docs/HW_PROBES.md`) but not yet implemented as firmware commands; FM audio routing (AFE/headset/speaker) is still open and shares the DSP PCM path.
- **Camera Sensor Driver (`hal/camera.c`):** GC6133/GC6153 register init tables, CAM DMA capture, and viewfinder scene depend on `cam10` passing.
- **PCM / Codec Playback:** WAV header parsing, `LIST/INFO` skip, DSP patch boot (`dsp_patch_data.h`), 48→16 kHz resampling, seeking (`±10 s`), and multi-folder `/MUSIC` + `/AUDIO` + `/SD` Music Player UI are implemented (`audio_wav.c`, `audio_pcm.c`), **but Audio DSP playback still produces no music sound on hardware** (system tones/beeps work; MP3/AMR/AAC decoders are not implemented). The DSP core is now identified as **ADSP-21xx-compatible** (`tools/adsp_dasm.py`), the AP<->DSP mailbox protocol is decoded and our driver is stock-complete (`audstart`/`audstop`, `0x82207CC8` FLEXI ctrl), and every stock DSP firmware module is loadable - the DSP firmware simply never starts its PCM task (`PCM_CTRL` stays at INIT), which is the remaining core-level gate.
- **Cellular / GSM / SIM Stack (Largest Gap):**
  - No SIM ATR/APDU driver (`SIM`/`SIM_2`).
  - No L1/TDMA/DSP modem radio bring-up (`L1`/`L1_2`), no RR/MM/CC/SMS state machines (`lapdm.c` implements L2 framing/state standalone with no L1 air transport yet). The TDMA unit itself has been started on HW (`0x83000018=1`, GSM frame geometry) as groundwork.
  - Voice calls, SMS, SIM contacts, and cell registration are unimplemented.

---

## Repository Layout

```text
.
├── firmware/
│   ├── Makefile                  # fw_ram.bin, fw_flash_gfh.bin, fw_ram_sched.bin, fw_superloop_gfh.bin, fw_dump_gfh.bin
│   ├── boot/                     # start.S, flash.ld, ram.ld, mk_gfh.py
│   ├── hal/                      # mt6261.h, usb_serial, lcd, sd, i2c, fm, btif, audio, audio_pcm, nor, keypad, headset, torch, irq
│   ├── bt/                       # BTstack Classic config + hci_transport_btif.c + hal_cpu/hal_time_ms
│   ├── services/                 # bus, settings, scene, sci_math, ui_core/input/power/shell, widgets, popup, audio_wav, img_dec, inflate, alarm, auth2fa, sha1, pomodoro, log, lapdm
│   ├── apps/                     # apps.c manifest, app_calc (scientific), app_clock, app_calendar, app_games, app_auth, app_sysmon, app_files, app_reader, app_photos, app_music
│   ├── kernel/                   # FreeRTOS ARM7EJ-S port (port.c, port_arm.S, mem.S, tasks.c, queue.c, semaphore.c)
│   ├── tools/                    # check_layers.py, psram_capture.py, host tests (test_*)
│   └── main.c                    # Composition root: boot sequence, FreeRTOS tasks / superloop, USB v2 + legacy consoles
├── simulator/                    # Host C99 + SDL/PPM simulator rendering the real UI (make -C simulator clean run)
├── docs/                         # STOCK_RE.md, HARDWARE_NOTES.md, DESIGN.md, SCHEDULER.md, BUILD_AND_FLASH.md, ...
│   └── reports/                  # Research reports (INDEX.md: RESEARCH, RE2 consolidation, GSM/AUDIO/SD, merged internet research)
├── mediatek_flash/               # Vendored MTK BROM flash/DA tool
├── lava_flasher.py               # Interactive curses TUI (SRAM boot, NOR backup, flash, restore)
├── lava_dbg.py                   # Host USB console v2 client
└── serial_mon.py                 # libusb-1.0 bulk serial console monitor
```

## Dependencies & Tracked Binaries

- `dump.bin` (4 MB stock flash dump) and `brom.bin` (64 KB BootROM dump) are tracked in this repository for offline analysis, `mk_gfh.py` header packing, and stock restore. Keep the repository **private** — `dump.bin` contains device-unique NVRAM (`NVD_IMEI`, `CALIBRAT`).
- **References** (`refs/`, ignored by git): [`ilyakurdyukov/mediatek_flash`](https://github.com/ilyakurdyukov/mediatek_flash) (vendored in `mediatek_flash/`), [`xobs/fernly`](https://github.com/xobs/fernly), and [`thepanoc95/GFP-105A-jailbreak`](https://github.com/thepanoc95/GFP-105A-jailbreak).

See [docs/BUILD_AND_FLASH.md](docs/BUILD_AND_FLASH.md) for toolchain installation, udev rules, and flashing instructions.
Research reports (stock RE, GSM/audio/SD, internet sweeps) are indexed in [docs/reports/INDEX.md](docs/reports/INDEX.md).
