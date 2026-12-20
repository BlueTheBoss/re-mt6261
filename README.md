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
| Custom XIP Slot | `0x00A000–0x2B0000` (unsigned `sig=0` GFH slot; `EXT_BOOTLOADER` jumps to `0x1000A5B0` with no hash check; `0x2B0000–0x2B4000` reserved for NOR settings pool) |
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

# 3. Host UI simulator (compiles UI C sources + renders the full scenario set, incl. Alarm/Authenticator/Pomodoro shots, & contact sheet)
make -C simulator clean run

# 4. Interactive flasher TUI (SRAM test boot, NOR backup, XIP slot flash/restore)
python3 lava_flasher.py

# 5. Live USB v2 debug console (after booting custom firmware)
python3 lava_dbg.py diag
```

| Build Artifact | Target / Purpose |
|---|---|
| `firmware/build/fw_flash_gfh.bin` | **Main XIP image** (`FreeRTOS` scheduler ON + UI shell + all HAL & v2 probes) |
| `firmware/build/fw_superloop_gfh.bin` | Pre-scheduler superloop XIP fallback (`!ENABLE_SCHEDULER`) |
| `firmware/build/fw_ram.bin` | 10 KB SYSRAM bring-up image (`0x70008800`) for risk-free SRAM testing |
| `firmware/build/fw_ram_sched.bin` | 10 KB SYSRAM FreeRTOS scheduler test image (`RAM_SCHED_TEST`) |
| `firmware/build/fw_dump_gfh.bin` | Legacy one-shot PSRAM dump payload |

---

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
- **Display & UI (`lcd.c`, `ui_core.c`, `ui_input.c`, `ui_power.c`, `ui_shell.c`):** `ST7735S`/`GC9106` panel init, `lcd_read_reg()` CS pacing, ISINK0–2 backlight clamping (`0..7`), band-by-band `lcd_set_window()` flush, aligned `lcd_dma_blit()` with `0x1001CA60` + `CLKGATE_CTL1_DMA` un-gate. UI overhaul implemented in firmware (preview/verify with the PC simulator shots in `simulator/out/`, the visual ground truth): H3 giant-date Home (TRACK/TIMER/TORCH rows, APPS centre softkey, MORE opens the quick sheet), S4 boot-log startup, status bar without wordmark, 20 themes with Mono Ice as factory default behind a live-preview theme switcher (`SCENE_THEME`), 12-hour clock by default (24H opt-in in Settings › CLOCK), JetBrains-Mono-derived bitmap fonts (MICRO folds to uppercase, BODY renders real case, HERO digits; brand shows ASCII `KOZO OS` until macron glyphs land), plus Alarm / Authenticator (TOTP) / Pomodoro apps (Alarm and Authenticator persist as SD-root `ALARMS.TXT` / `AUTH.TXT` text files); earlier fixes retained: separated off-charge vs. low-battery shutdown, restored display/activity timer on off-charge exit, fixed T9 digits/`Abc`/repeat keys, lock-screen key forwarding, Home/Launcher/Settings/Tools/Hex Inspector glitches.
- **SD / MSDC0 (`sd.c`):** Verified PIO FAT32 mount & sector reads (`div=32`, 4-slot MBR parsing, SDHC `CMD16` skip, unaligned `buf512`, GPT4 timeouts); fixed missing `CLKGATE_CTL1_DMA` un-gate and SDHC handling in `sd_read_sector_dma_ex()` (`sddma` verification command); added FAT chain-walking range reads (`sd_read_clus_range`) backing Files subdirectory browsing, whole-file HEX paging and sliding 4 KiB Reader windows; added the SD write path (CMD24 PIO + FAT/dirent updates) behind confirmed Delete / Rename / Save Log actions, plus Settings Format SD (HW verdict pending).
- **Bluetooth (`btif.c`):** Added `btif_rx_pump()`, cumulative `rxtot` counter, per-chunk ACK wait in `bt_patch_download()`, erased-flash guard (`0xFFFFFFFF`), extracted stock 47-byte `LID79 (MP33_004)` defaults from `secmain.bin @ 0xF03697D0` (`bt_lid79_build_params()`), and exposed `btpatch [pump|down|seq]`.
- **FM Radio (`fm.c`):** Transcribed the stock 31-entry init table and both CTRL tune streams, and corrected power to the VCAMA LDO (DCL id8, `0xA0700130`) with the stock power/reset/clock order (RE2); `fmprobe` now reads back the expected finals and reg62 health. Chip response is still HW-pending.
- **Camera / HW I²C (`i2c.c`, `main.c`):** Fixed clock gate/GPT4 timeouts in `i2c_hw_*`, added `i2c_hw_probe_txrx()` and `cam10` (`probe_camera_cam10()`) with back-to-back `+0x0C` waveform sampling across slave `0x80`/`0x82`/`no_start` controls, and restored GPIO43/44 after scans so `LSRSTB` stays intact.
- **Audio & FTL (`audio.c`, `nor.c`, `lapdm.c`, `log.c`):** Fixed PMU speaker amp EN-before-CON7 ordering and beep durations; transcribed `secmain.bin` AFE digital/DAC registers (`0x82CD0000` + `0xA0720060`) into `audio_afe_enable()` (`audafe`); built a read-only FTL + FAT12 reader (`nor_ftl_read_file()`, verified host-side against `dump.bin`, exposed via privacy-safe `btnvr`); fixed LAPDm `REJ`/`DISC`/`UA`/`DM` handling and IRQ-safe `os_log`.

### RE Milestones & Corrections Consolidated
- **Sec-main & ALICE_2 fully decompressed statically:** `secmain.bin` (`1,470,428 B`) and `alice2_decomp_translated.bin` (`1,571,040 B`) plus `DCMGBODY` (5/5), `Island A` (15/15), and `Island B` (60/60) were reconstructed offline (the `ALICE_2` translated image at `0x1024C800` is the sec-main preset dict, superseding the old PSRAM HW capture path).
- **GPRS/TCP/IP & Vibrator closed:** Only 41/108 MAUI tasks exist in stock (`GPRS`/`TCPIP`/`WAP`/`PPP` are uninstantiated; `COMP128`/AES live on the SIM); hardware testing confirmed **no vibrator motor is populated** (VIBR LDO works electrically only) and **headset detect uses GPIO52** (`DIN1` bit 20).

---

## What Is Left for the Device

### 1. Pending On-Device Hardware Probes (`fw_flash_gfh.bin` Ready)
Flash `fw_flash_gfh.bin` and run these diagnostic commands one at a time via `python3 lava_dbg.py`:
- **`cam10`:** Determine `I2C_STA0C` bit 15 busy/done waveform polarity and confirm `GC6133` (`0xBA`) / `GC6153` (`0x61:0x53`) presence vs. stuck-low SDA.
- **`fmprobe`:** Confirm whether the VCAMA-LDO power sequence wakes FM FSPI and whether the expected finals + reg62 health read back (headset inserted as antenna).
- **`btpatch down` / `btpatch` / `btnvr`:** Confirm whether BT RX emits Command Complete / script events after patch download and whether `BTIF_CTRL=1` (RXIE) or DMA ch15/16 is required. `MP33_004` is absent from this unit's FTL (RE2), so the sec-main defaults are used.
- **`audafe 1`:** Verify AFE digital/DAC power-up (`0x82CD0000`) on real hardware.
- **`sddma` / `panel`:** Confirm SD GDMA channel/control matching against PIO (`match=1`) and record the unit's physical panel ID (`0x89F0` vs `0x9108`) + GPIO47 strap.

### 2. Unimplemented Firmware Subsystems
- **SPI NOR Erase / Program & settings persistence (`hal/nor.c`, `ui_power.c`):** the SFI erase/program driver is implemented behind `NOR_WRITE_ENABLE` (flash images default to `NOR_WRITE=1`, RAM images pin 0; override with `make NOR_WRITE=0`) and runs from PSRAM (`.psram_text`, copied by `irq_init()`), so it costs no SRAM. **Root cause of the "device crashes/reboots on any settings change" bug:** the stock EF7016 `DIRECT_CTL=0xEB0B57F0` has bit31 set for the quad XIP read (CMD1 `0xEB`), and the transcribed MAC-enable copied that into `MAC_CTL` bit 4 (`MAC_SIO_SEL`). That framed every MAC command (JEDEC `9F`, RDSR `05`, erase `20`, program `02`) for four data lines while the flash is in single-SPI mode, so the flash never answered (`GPRAM=FFFFFF9F`, `JEDEC=FFFFFF`); a settings change then polled a stuck RDSR for the full 3 s timeout with IRQs disabled, which is the freeze/reboot seen on the device. The only write path proven on this phone is the BROM DA (`mediatek_flash/payload/sfi.h`): it sends every command with `qpi=0` (bit 4 clear) and never rewrites the COMBO_MEM_SFI table. `sfi_go()` now matches it, the redundant stock `0x50`/`0x01 02 02` status-register init sequences were dropped, and the bootloader's own EF7016 table is left untouched. HW verdict pending: `sfiprobe` (JEDEC `EF7016` + RDSR + `0x03` read) and `nortest` (erase/program/readback/restore of scratch pool sector `0x2B3000`); until they pass, the RAM copy of `sys_cfg_t` remains authoritative. (Alarm/Authenticator SD `.TXT` persistence is separate SD text I/O and is not NOR-gated.)
- **Bluetooth Host Stack & Patch Storage:** `bt_patch_download()` reads the 29 KB patch from stock XIP `0x1007C9E6` (needs bundling or streaming if that flash range is erased), and L2CAP/RFCOMM/HFP/A2DP/pairing/`@BT` persistence are not implemented.
- **FM Tuning & Audio Routing:** Frequency tuning, RSSI seek, stereo/mono, and AFE/headset routing still need implementation on top of `fm_init()`.
- **Camera Sensor Driver (`hal/camera.c`):** GC6133/GC6153 register init tables, CAM DMA capture, and viewfinder scene depend on `cam10` passing.
- **PCM / Codec Playback:** The WAV PCM path (`hal/audio_pcm.c` + `services/audio_wav.c` + Music app) streams into DSP DPRAM (`0x82200000`), but the AFE/DSP verdict is HW-pending; MP3/AMR/AAC decoders are not implemented (tone/click synthesis remains the fallback).
- **Cellular / GSM / SIM Stack (Largest Gap):**
  - No SIM ATR/APDU driver (`SIM`/`SIM_2`).
  - No L1/TDMA/DSP modem radio bring-up (`L1`/`L1_2`), no RR/MM/CC/SMS state machines (`lapdm.c` implements L2 framing/state standalone with no L1 air transport yet).
  - Voice calls, SMS, SIM contacts, and cell registration are unimplemented.

---

## Repository Layout

```text
.
├── firmware/
│   ├── Makefile                  # fw_ram.bin, fw_flash_gfh.bin, fw_ram_sched.bin, fw_superloop_gfh.bin, fw_dump_gfh.bin
│   ├── boot/                     # start.S, flash.ld, ram.ld, mk_gfh.py
│   ├── hal/                      # mt6261.h, usb_serial, lcd, sd, i2c, fm, btif, audio, nor, keypad, headset, torch, irq
│   ├── services/                 # ui_core, ui_input, ui_power, ui_shell, alarm, auth2fa, sha1, pomodoro, log, lapdm
│   ├── kernel/                   # FreeRTOS ARM7EJ-S port (port.c, port_arm.S, mem.S, tasks.c, queue.c, semaphore.c)
│   ├── tools/                    # check_layers.py, psram_capture.py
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
