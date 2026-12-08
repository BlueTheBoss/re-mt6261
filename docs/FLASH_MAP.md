# Lava A3 (`MT6261`) Memory & Flash Map

All offsets and headers below were verified against a full 4 MB (`0x400000` bytes) SPI NOR dump (`dump.bin`) and 64 KB internal BootROM (`brom.bin`), and cross-checked against the [MT6261 BootROM disassembly](https://github.com/RuslanZS/MT6261_BootROM) (`Memory Map.txt` plus its own code).

## 0. Address Space at a Glance

| Range | Size | Contents |
|---|---|---|
| `0x00000000`–`0x0FFFFFFF` | 256 MB window | PSRAM window (4 MB on-die RAM, mirrored at 8 MB offsets); **only visible when `EMI_REMAP` selects bank 0** — see section 3 |
| `0x10000000`–`0x1FFFFFFF` | 256 MB window | SPI NOR flash, XIP (chip is 4 MB, `0x10000000`–`0x103FFFFF`) |
| `0x70000000`–`0x7000CFFF` | 52 KB | On-chip SRAM (BROM map; our usable window ends at `0x7000B000`) |
| `0x80000000`–`0x80000008` | 8 B | Chip config block (mirror at `0xA0000000`) |
| `0x82000000`–`0x82CFFFFF` | ~13 MB | Modem/DSP system: DP RAM `0x82200000`, AFE `0x82CD0000` |
| `0x83000000`–`0x830FFFFF` | 1 MB | Modem peripherals (TDMA, FCS, GPRS cipher, BSI, BPI) |
| `0xA0000000`–`0xA0FFFFFF` | 16 MB | Peripheral registers (see [HARDWARE_NOTES.md](HARDWARE_NOTES.md) section 1) |
| `0xFFF00000`–`0xFFFFFFFF` | 64 KB | Boot ROM, mirrored every 64 KB |

## 1. SPI NOR Flash Layout (`Winbond 0xef7016`, 4 MB)

Physical flash maps into CPU XIP address space starting at `0x10000000`.

| Flash Offset | End Offset | XIP Address | Region / Contents | Notes |
|---|---|---|---|---|
| `0x000000` | `0x000800` | `0x10000000` | `SF_BOOT` | Serial flash boot header (keep untouched) |
| `0x000800` | `0x002800` | `0x10000800` | `BL1` (GFH `sig=1`) | Signed 1st-stage bootloader; loads to `0x70006000` |
| `0x002800` | `0x00A000` | `0x10002800` | `EXT_BOOTLOADER` (GFH `sig=1`) | Signed 2nd-stage bootloader; XIP at `0x10002800` |
| `0x00A000` | `0x00A5B0` | `0x1000A000` | Main MAUI `GFH` Header (`sig=0`) | **Unsigned** (`sig_type=0`); `load_addr=0x1000A000`, `jump_off=0x5B0` |
| `0x00A5B0` | `0x0C2FDC` | `0x1000A5B0` | Stock Primary MAUI ROM | ARM vector table entry at `0x1000A5B0` (`custom firmware entry`) |
| `0x0C33DC` | `0x2B478C` | `0x100C33DC` | Secondary MAUI / ALICE | Nested GFH at `0x0C33DC`; `DCMGBODY` (`0x16CC20`), `ALICE_2` (`0x17F5E0`). `0x0C3428` is a length-prefixed data-chunk header, **not** an ASCII `ZIMAGE` tag (that string is absent from the dump). |
| `0x2B4800` | `0x2B5000` | `0x102B4800` | `LAVAMOD2` | Vendor data / jump stub |
| `0x2B5000` | `0x300000` | `0x102B5000` | FTL / FAT12 / `NVRAM` | Contains `NVD_IMEI` (`0x2BDC40`), `CALIBRAT` (`0x2BDC60`), backup at `0x2FE000` |
| `0x300000` | `0x400000` | `0x10300000` | Empty Tail (1 MB) | Erased (`0xFF`) in stock dump |

### Safe Custom Firmware Slot
- **Allowed write range:** `0x00A000` – `0x2B5000` (`0x2AB000` bytes / ~2.67 MB), sector-aligned (`4 KB`).
- **Protected regions (never erase/overwrite):**
  - `0x000000` – `0x00A000` (signed bootloaders — modifying these bricks USB/cold boot unless resigned)
  - `0x2B5000` – `0x300000` (unique radio calibration & `NVD_IMEI`)

### Unsigned GFH Header Patch (`boot/mk_gfh.py`)
`EXT_BOOTLOADER` validates the main ROM GFH header at `0x1000A000` without checking a signature (`sig_type=0`):
- `0x00`: `"MMM\x01"` + GFH `FILE_INFO` (`"FILE_INFO"` at `0x08`)
- `0x1B`: `sig_type = 0x00` (u8; `0x17` is the top byte of `file_ver` — older docs said `0x17` by coincidence of values, see `STOCK_RE.md` §2)
- `0x1C`: `load_addr = 0x1000A000` (little-endian `uint32`)
- `0x20`: `file_len` (little-endian `uint32`, total bytes including `0x5B0`-byte header)
- `0x28`: `offset = 0x5B0`; `0x30`: `jump_offset = 0x5B0` (both must be set)
- Execution starts at `0x1000A000 + 0x5B0 = 0x1000A5B0` (`load + jump_offset@+0x30`).

---

## 2. On-Chip SYSRAM Map (`0x70000000–0x7000B000`)

Observed in `brom.bin` vector/boundary table (`0x0020–0x0034`, `0x81EC–0x81F0`):

| Address Range | Purpose in BROM / Bare-Metal |
|---|---|
| `0x70000000` – `0x70005FFF` | Internal BROM runtime state, USB buffers (`0x700040xx`), stack (`0x70002xxx`/`0x70004xxx`) |
| `0x70006000` – `0x70007FFF` | Stock `BL1` load region (`EXT_BOOTLOADER` / `fernly` loader area) |
| `0x70008000` – `0x70008340` | `mediatek_flash` `simple_da` (`payload.bin`) |
| `0x70008800` – `0x7000AFFF` | `fw_ram.bin` load + `.data` + `.bss` + stack (`_stack_top = 0x7000B000`, 10 KB) |

> **Important:** `brom.bin` sets the upper SYSRAM boundary at `0x7000B000` (unlike MT6260's `0x7000C000`). Do not place `_stack_top` above `0x7000B000`.

---

## 3. PSRAM Window & Boot-Engine Remap (`0xA0510000`)

The MT6261 has two address banks selected by `EMI_REMAP`, a 16-bit register at
`0xA0510000` ("boot configuration block", same base we call `SFI_REMAP`):

| Value | Meaning |
|---|---|
| `0` | Boot jump code at `0x0` (what the BROM leaves behind) |
| `2` | Flash in bank 0, RAM in bank 1 |
| `3` | **Flash in bank 1 (`0x10000000`), RAM/PSRAM in bank 0 (`0x00000000`)** |

Evidence:

- The BROM's own RAM test at `0xFFF07380` saves `EMI_REMAP`, writes `3`, stores
  `0x5A5A5A5A` at `0x00000000`/`0x00000004`, then restores the saved mode. Mode 3 is
  therefore what makes `0x0` writable RAM.
- Stock app reset (`dump.bin @ 0x1000A6A0`) copies its 128-byte vector table to
  `0x00000000` and stages a table at `0x003FB000` (4 MB − 20 KB), so the stock app runs
  in mode 3.
- The flash image keeps its copy at `0x10000000`, confirming the bank mirror.

Implications for our firmware:

- The BROM leaves mode `0`, so a plain read of `EMI_REMAP` returns `0` and `0x0` is
  boot code, not RAM. This is why the first `R` probe printed `PSRAM r=0 0/3`.
- `hal/irq.c`'s `irq_init()` sets `EMI_REMAP = 3` (read-modify-write) before installing
  the vector table at `0x0`, matching the stock app. It **is called** at
  boot in the default scheduler flash build (`main.c`, under
  `ENABLE_SCHEDULER`); the superloop fallback build does not call it.
  Flash stays at `0x10000000` either way.
- A `psram_probe` diagnostic (save mode, switch to 3, read/write-test one word at
  `0x100000`/`0x200000`/`0x300000`, restore) previously confirmed 4 MB writable at
  `0x0`: `PSRAM 3>3 3/3 1`.
- Writable PSRAM is assumed to be `0x00000000`–`0x003FAFFF` (top 20 KB belongs to the
  modem/staging area). A 128×160 RGB565 framebuffer is 40 KB, so the window is large
  enough for full-frame composition plus LCD DMA output.
