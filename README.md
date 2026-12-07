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
│   ├── Makefile                # Builds SRAM (fw_ram.bin) and XIP GFH (fw_flash_gfh.bin) images
│   ├── ram.ld                  # SRAM link script (0x70008800..0x7000B000, 10 KB)
│   ├── flash.ld                # SPI NOR XIP link script (0x1000A5B0 + SRAM 0x70008000..0x7000B000)
│   ├── include/
│   │   ├── mt6261.h            # MT6261 MMIO registers (clocks, WDT, GPIO, KPD, PMU, RTC, LCD, USB)
│   │   ├── lcd.h               # Serial LCD driver API (ST7735S / GC9106) & DMA/PIO blits
│   │   ├── renderer.h          # 16-color lofi palette, 2 KB band compositor, Bayer wipe, telemetry
│   │   ├── fonts.h             # 6x8, 3x5, and 10x16 clock bitmap fonts
│   │   ├── keypad.h            # Verified Lava A3 keypad matrix mapping
│   │   ├── sd.h                # MSDC0 SD/MMC + FAT32 driver API (WIP)
│   │   ├── audio.h             # AFE + PMU_SPK driver API (WIP)
│   │   └── usb_serial.h        # Bare-metal USB EP1 console & usb_printf API
│   ├── src/
│   │   ├── start.S             # ARMv5TE reset & exception stacks, WDT disable, .data/.bss/.noinit setup
│   │   ├── main.c              # Hardware keep-alive, OS loop, backlight/sleep, USB debug shell
│   │   ├── lcd.c               # Serial LCD interface, panel init sequences, .ramfunc blits
│   │   ├── usb_serial.c        # Polled Mentor MUSB EP1 console (adapted from xobs/fernly)
│   │   ├── renderer.c, fonts.c # Band-composited UI renderer & bitmap fonts
│   │   ├── keypad.c            # Lava A3 keypad scanner
│   │   ├── ui_frame.c, ui_home.c, ui_tree.c, ui_settings.c
│   │   ├── ui_apps.c, ui_time.c, ui_math.c, ui_notes.c, ui_phone.c
│   │   ├── ui_games.c, ui_misc.c, ui_eng.c, ui_tools.c
│   │   ├── sd.c                # MSDC0 SD card + FAT32 reader (CMD0..CMD17 ok; data read WIP)
│   │   └── audio.c             # AFE + PMU_SPK audio init/beep (requires MD2GSYS DSP for PCM)
│   └── tools/
│       └── mk_gfh.py           # Prepends unsigned 0x5B0-byte GFH header from dump.bin
├── lava_flasher.py             # Interactive curses TUI (build, RAM boot, backup, flash, restore)
├── serial_mon.py               # libusb-1.0 USB bulk console client for fw_ram.bin
└── docs/
    ├── FLASH_MAP.md            # Verified 4 MB SPI NOR & 44 KB BROM SYSRAM memory maps
    ├── HARDWARE_NOTES.md       # MMIO registers, GPIO init table, LCD SIF & PMU findings
    └── BUILD_AND_FLASH.md      # Toolchain setup, udev rules, safe RAM test & flash workflow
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
- [x] Full bare-metal UI/OS (`fw_flash_gfh.bin`): lofi idle home scene, scrollable tree launcher, categorized settings (`g_cfg` in `.noinit`), time tools (`clock`, `stopwatch`, `timer`, `pomodoro`, `worldclk`, `cal`), math/converters (`calc`, `baseconv`, `unitconv`, `tip_split`, `bmi`, `discount`), T9 notes/todo/habits/PIN notes, RFC 6238 `2fa.app`, `files.app`, `storage.app`, 9 games + high scores, randomisers/screensavers, and engineer tools (`kpd_test`, `lcd_test`, `neofetch`, `gpioview`, `hexview`, `ascii`, `colpick`, `selftest`, `sensors`, `debug`)
- [x] USB charger detection (`PMU_CHR_CON5[10]` `CHRDET` verified on hardware)
- [x] Cold-boot USB CDC-ACM stack (`VID 0x0E8D`, `PID 0x0003` -> `/dev/ttyACM0`) with `USB_PHY_CON0`/`CON4` (`0xA09108C0`/`C4`) init, `EP0` enumeration, in-RAM ring-buffer logger (`log.c`), `eng/debug.app`, and USB debugger commands (`log`, `sd`, `usb`, `aud`, `v`, `r`, `w`)
- [x] Battery `VBAT` (`AUXADC` @ `0xA0790000` + `PMIC_CTRL10` + `EFUSE_AUXADC_CAL` @ `0xA01C0200`): calibrated live readings (`3988..4004 mV`) + interactive calibration in `sensors.app`
- [x] Rear torch LED (`GPIO 1`): verified on hardware (`torch.app` also supports cycling candidate outputs with `LEFT`/`RIGHT`)
- [x] Sound (`PMU_SPK` @ `0xA0700D00`): key clicks, plug/unplug tones and `aud` chime — verified on hardware, readback `CON0=0x0031 CON3=0x4800 CON6=0x0800 CON7=0x0100` (amp must be enabled before the analog fields are written; muted on screen-off, respects the silent profile)
- [x] Rendering overhaul (verified on hardware): batched band streaming replaces per-pixel CS read-modify-write (glyphs, clock digits, status cluster), cached status/progress, single-window status repaint, cheap box borders, 17-band curtain wipe, non-blocking softkey feedback and backlight fade, rain/cat/lamp delta redraws, 1 Hz RTC cache, and a tuned `VBAT` EMA. See [docs/RENDERING_NOTES.md](docs/RENDERING_NOTES.md) and the `spd` pacing command.
- [x] USB hot replug (verified on hardware): bus-reset recovery flushes/re-arms EP0+EP1/EP2, re-asserts `DPPULLUP`, rewrites `POWER`, plus a polled `FADDR==0` fallback; `serial_mon.py` reattaches through the kernel `cdc_acm` driver and reconnects on its own instead of hanging
- [ ] SD card (`MSDC0` @ `0xA0130000`): `CMD0` currently times out (`SDC_STA=0x8003`, `SDC_CMDSTA=0`) — needs unidentified `MSDC0` clock/mux gate
- [ ] GSM baseband / Bluetooth / Camera: requires `MD2GSYS` DSP firmware boot and subsystem bring-up
