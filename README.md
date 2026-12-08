# Lava A3 (`MT6261`) Bare-Metal Reverse Engineering & Custom Firmware

Experimental bare-metal firmware, flash/RAM tooling, and hardware reverse-engineering documentation for the **Lava A3** feature phone (`MediaTek MT6261`).

> **Warning:** Flashing modified images carries brick/bootloop risk. **Never** overwrite stock bootloaders (`0x000000–0x00A000`) or NVRAM/IMEI/calibration (`0x2B5000–0x300000`), always keep a verified 4 MB backup (`dump.bin`), and test changes in SRAM via `fw_ram.bin` (`[2]` in `lava_flasher.py`) before touching SPI NOR flash.

## Hardware & Stock Firmware Identified

| Property | Observed Value |
|---|---|
| SoC | MediaTek `MT6261` (`HW = 6261:8000`, `SW = CB01:0001`, BROM `0x05`) |
| CPU | ARM7EJ-S (`-march=armv5te`) |
| USB BROM ID | `0e8d:0003` (hold `0` or `*` while plugging powered-off phone) |
| SPI NOR Flash | Winbond `0xef7016` (4 MB / 32 Mbit, `sr1=0x94`, `sr2=0x03`, `sr3=0x60`) |
| Stock Firmware Build | `ZB1803_INDIA_PCB01_gsm_MT6261_S00.LAVA_A3_032_024_V3_0_M017_20191107_ENG_IN.bin` |
| Stock HW Tag | `LAVA61M_2432_11C_HW` (`2019/11/07 15:07`, `11CW1352MP`) |
| LCD Controllers | `ST7735S` / `GC9106` (128x160 RGB565, serial interface at `0xA0450000`) |
| Custom XIP Slot | `0x00A000–0x2B5000` (unsigned `sig=0` GFH MAUI slot; `EXT_BOOTLOADER` jumps to `0x1000A5B0`) |

## Repository Layout

```
.
├── firmware/
│   ├── Makefile                  # fw_ram.bin (SRAM) + fw_flash_gfh.bin (XIP); layer checker gate
│   ├── boot/                     # start.S, flash.ld, ram.ld, mk_gfh.py (GFH packer)
│   ├── hal/                      # mt6261.h (MMIO), lcd.c, usb_serial.c, keypad.c, sd.c, audio.c, irq.c/.h
│   ├── services/                 # ui_core (render/themes/fonts), ui_input (T9), ui_power (battery/cfg), ui_shell (scenes), log.c, lapdm.c
│   ├── kernel/                   # FreeRTOS port (port/port.c, tasks.c, queue.c, semaphore.c) — linked; scheduler default ON
│   ├── tools/check_layers.py     # four-layer include checker (make check-layers)
│   └── main.c                    # composition root: boot, diag screen, superloop, USB console
├── lava_flasher.py               # Interactive curses TUI (build, RAM boot, backup, flash, restore)
├── serial_mon.py                 # libusb-1.0 USB bulk console client
├── simulator/                    # PC host simulator: renders the real UI to PNG screenshots (make -C simulator run)
└── docs/
    ├── FLASH_MAP.md              # Address space, 4 MB SPI NOR, SYSRAM, PSRAM remap
    ├── HARDWARE_NOTES.md         # MMIO registers, LCD SIF, PMU/RTC battery-hold findings
    └── BUILD_AND_FLASH.md        # Toolchain setup, udev rules, safe RAM test & flash workflow
```

## Dependencies & Tracked Binaries

The stock flash and BROM dumps (`dump.bin`, `brom.bin`) are **tracked in this repository** so that a fresh clone can build `fw_flash_gfh.bin`, restore stock, and validate images without a separate download. `dump.bin` contains the device-unique NVRAM (`NVD_IMEI`, `CALIBRAT`) — treat this repository as **private** and do not publish it.

- **Flash / BROM tool:** [`ilyakurdyukov/mediatek_flash`](https://github.com/ilyakurdyukov/mediatek_flash) is vendored under `mediatek_flash/` (`mtk_dump` + `payload/payload.bin` built with `EXTRA_CFLAGS="-fno-jump-tables"`)
- **Reference codebases** (ignored via `refs/`, clone separately):
  - [`xobs/fernly`](https://github.com/xobs/fernly) — MT6260/MT6261 register map, USB EP1 serial console, PMIC keep-alive (`PMIC_CTRL9/10`), and ISINK backlight bank layout
  - [`thepanoc95/GFP-105A-jailbreak`](https://github.com/thepanoc95/GFP-105A-jailbreak) — GFH packing reference (`tools/firm-switch/main.c`; note `tools/openphone/arch/arm/mt6261/mt6261.h` uses legacy `0x80xxxxxx` bases that do not match MT6261 `0xA0xxxxxx`)

See [docs/BUILD_AND_FLASH.md](docs/BUILD_AND_FLASH.md) for step-by-step setup instructions.

## Current Status & Open Bring-Up Items

- [x] Full 4 MB flash (`dump.bin`) and 64 KB BROM (`brom.bin`) dumped and analyzed
- [x] Verified byte-for-byte flash/restore workflow in [lava_flasher.py](lava_flasher.py)
- [x] Identified LCD interface (`0xA0450F80`/`0xA0450F90`), `ST7735S`/`GC9106` init sequences, stock GPIO config struct (`0x10083c14`, MODE words at `0x10083c3c`), PMU ISINK banks, and unsigned GFH boot flow
- [x] Fixed `GPIO_DIN` offset (`0x0400`), removed blocking `LCD_STA & 0x01` SIF stall, added PMIC keep-alive (`PMIC_CTRL9/10`), added bare-metal USB EP1 debug console, and corrected SYSRAM stack ceiling from `0x7000C000` to `0x7000B000` (matching `brom.bin` `0x0034`/`0x81ec`)
- [x] Applied the stock board pin table (keypad pinmux + GPIO 47 pull-down strap), switched the WDT disable to the BootROM's 32-bit read-modify-write, calibrated `delay_ms()` for the ~260 MHz core, and made aborts trigger a WDT software reset
- [x] Verified SRAM boot with the fixed `0x7000B000` stack ceiling (`[2]` + `serial_mon.py`): firmware stays online, and the USB console and keypad matrix work
- [x] Brought up the LCD backlight: stock drives three ISINK channels `0xC00/0xC10/0xC20`, and the missing `0xC00` (ISINK0) was the LCD channel
- [x] Fix the white panel: `CLK_CONDH[6:4] = 5` (26 MHz XTAL for LCD SIF when MPLL is off) and `GPIO 45` mode 1 in `lcd_hw_reset()` (`0x10034d70`) bring up the display cleanly with working `LAVA A3 BAREOS` UI, colors, and keypad
- [x] Add `RTC_BBPU` / `RTC_WRTGR` (`0xA0710000` / `0xA0710074`) battery power latch, disable BL1 AHB cache (`0xA0530000`) and re-enable it for SPI NOR only, pace `LCD_SIF` via `GPT4` at `260 MHz` (`132 MHz` MPLL SIF), and verify cold battery boot from SPI NOR (`fw_flash_gfh.bin`)
- [x] Overclock the core: MPLL multiplier 8 (`o4`) validated on hardware and now applied at boot (measured against the stock multiplier, with automatic stock/XTAL fallback); live `o0..o4` switching (`o0` = 26 MHz XTAL, `o2` = stock BL1 clock, `o4` = max)
- [x] Four-layer restructure (`boot/` + `hal/` + `services/` + `main.c`, `make check-layers`); hybrid UI implemented 2026-12-08/09 (old designs' look, new engine): PSRAM backbuffer + dirty/diff-flush renderer (`ui_core`), input FSM + T9 (`ui_input`), battery gauge + power states + sequenced sleep/wake + single-owner KPLED (`ui_power`), scene shell with old-style Home/drawer + Settings/Files+Hex/Signal/Stopwatch/About + overlays + boot splash (`ui_shell`) — **HW-verified working on device** (2026-12-09; slow-UI freeze fixed via UI stack 224→384w + diff flush + cached audio init), 75 simulator shots in `simulator/` (incl. Calculator/Calendar/Countdown/Reader/Monitor/Input Lab/Torch Tools/Snake/Simon from `docs/NEW_APPS.md`). Settings persistence is RAM-only until the HAL NOR-write path is HW-proven (save reports failure honestly). See `docs/DESIGN.md`
- [x] Premium motion pass: boot splash (~1.1 s, skippable), staggered home entrance, 80 ms ease-out pill glides, press physics, modal entrances, smooth sequenced screen on/off (fade completes before panel off), KPLED AUTO (3 s activity hold)/ON/OFF
- [x] Battery/charger sensing in superloop: AUXADC `VBAT` with origin scaling + EMA filter, `PMU_CHRDET` edge logging, `kpd_poll()` key events over USB
- [x] **Battery-only cold boot verified**: PMU 26 MHz ungate before RTC latch, `BBPU |= 0x430C` + `WRTGR` commit, stock tail (clear `RTC_PDN1` bits[3:1], write `POWERKEY1/2` keys `0xA357/0x67D2`, default `OSC32CON`), leave USBDL (`STRUP_CON0` EN clear + `CHR_CON10` RST), `STRUP_CON2` flag `0x010D`, `PMIC_CTRL9` watchdog timeout `0x37`. Symptom of the missing tail: device runs while PWRKEY is held and dies immediately on release despite `BBPU` reading `0x000D`
- [x] USB console (flash + RAM builds): EP0 enumeration wait when a host/charger is present; line commands `i` (diag + USB counters), `v` (VBAT + all AUXADC), `k` (keypad regs), `l` (KPLED), `log` (OS log), `p<hex>` (MMIO read). RAM boot (`[2]`) logs over EP1 even when flash-boot enumeration fails, because BROM/simple_da enumerates first
- [x] FreeRTOS kernel: linked and **default ON** in the flash build (SWI frame-rotation freeze fixed + HW-verified 2026-12-08, see `docs/SCHEDULER.md`); `fw_superloop_gfh.bin` remains the fallback
- [x] SD card (`MSDC0` @ `0xA0130000`, PIO): CMD0-7/16/17 verified — FAT32 mount + sector readback, automatic clock-divider trial (div=32 chosen by signature verify), console `sd`/`sdsec`; DMA path parked (stock GDMA layout in STOCK_RE §13.3)
- [x] USB debug console v2 (`lava_dbg.py` host client): tokenized commands with END framing — memory/register dumps, task/heap/crash introspection, per-driver probes, write denylist (see `docs/DESIGN.md` + `lava_dbg.py --help`)
- [ ] Bluetooth: BTIF TX proven (`btcmd` HCI_Reset sent), RX event path silent — likely needs patch download first (not yet exposed); script params (NVRAM LID79) still unsourced
- [ ] Camera: SCCB pins have no latchable internal pullup and idle low (cam9 A/B identical garbage) — not viable without board-level pulls
- [ ] GSM baseband: LAPDm core implemented, blocked on L1/DSP patch (absent from `dump.bin`)
