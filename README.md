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
│   │   ├── lcd.h               # Serial LCD driver API (ST7735S / GC9106)
│   │   └── usb_serial.h        # Bare-metal USB EP1 console & usb_printf API
│   ├── src/
│   │   ├── start.S             # ARMv5TE reset vector, WDT disable, stack/.data/.bss setup
│   │   ├── main.c              # Hardware keep-alive, LCD test UI, keypad matrix, USB debug shell
│   │   ├── lcd.c               # Serial LCD interface, panel init sequences, 5x7 font & primitives
│   │   └── usb_serial.c        # Polled Mentor MUSB EP1 console (adapted from xobs/fernly)
│   └── tools/
│       └── mk_gfh.py           # Prepends unsigned 0x5B0-byte GFH header from dump.bin
├── lava_flasher.py             # Interactive curses TUI (build, RAM boot, backup, flash, restore)
├── serial_mon.py               # libusb-1.0 USB bulk console client for fw_ram.bin
└── docs/
    ├── FLASH_MAP.md            # Verified 4 MB SPI NOR & 44 KB BROM SYSRAM memory maps
    ├── HARDWARE_NOTES.md       # MMIO registers, GPIO init table, LCD SIF & PMU findings
    └── BUILD_AND_FLASH.md      # Toolchain setup, udev rules, safe RAM test & flash workflow
```

## External Dependencies

This repository intentionally `.gitignore`s private flash/BROM dumps (`dump.bin`, `brom.bin`) and third-party source trees:

- **Flash / BROM tool:** [`ilyakurdyukov/mediatek_flash`](https://github.com/ilyakurdyukov/mediatek_flash) (`mtk_dump` + `payload/payload.bin` built with `EXTRA_CFLAGS="-fno-jump-tables"`)
- **Reference codebases:**
  - [`xobs/fernly`](https://github.com/xobs/fernly) — MT6260/MT6261 register map, USB EP1 serial console, PMIC keep-alive (`PMIC_CTRL9/10`), and ISINK backlight bank layout
  - [`thepanoc95/GFP-105A-jailbreak`](https://github.com/thepanoc95/GFP-105A-jailbreak) — GFH packing reference (`tools/firm-switch/main.c`; note `tools/openphone/arch/arm/mt6261/mt6261.h` uses legacy `0x80xxxxxx` bases that do not match MT6261 `0xA0xxxxxx`)

See [docs/BUILD_AND_FLASH.md](docs/BUILD_AND_FLASH.md) for step-by-step setup instructions.

## Current Status & Open Bring-Up Items

- [x] Full 4 MB flash (`dump.bin`) and 64 KB BROM (`brom.bin`) dumped and analyzed
- [x] Verified byte-for-byte flash/restore workflow in [lava_flasher.py](lava_flasher.py)
- [x] Identified LCD interface (`0xA0450F80`/`0xA0450F90`), `ST7735S`/`GC9106` init sequences, stock GPIO config table (`0x10083c14`), PMU ISINK banks, and unsigned GFH boot flow
- [x] Fixed `GPIO_DIN` offset (`0x0400`), removed blocking `LCD_STA & 0x01` SIF stall, added PMIC keep-alive (`PMIC_CTRL9/10`), added bare-metal USB EP1 debug console, and corrected SYSRAM stack ceiling from `0x7000C000` to `0x7000B000` (matching `brom.bin` `0x0034`/`0x81ec`)
- [ ] Verify SRAM boot with the fixed `0x7000B000` stack ceiling (`[2]` + `serial_mon.py`) so LCD, backlight, keypad matrix, and USB console stay online without resetting
- [ ] Add `RTC_BBPU` (`0xA0710000 = 0x4308`) latch + verify cold battery boot from SPI NOR (`fw_flash_gfh.bin`)
- [ ] Reverse engineer / bring up GSM baseband & audio peripherals
