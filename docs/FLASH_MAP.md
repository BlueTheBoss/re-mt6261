# Lava A3 (`MT6261`) Memory & Flash Map

All offsets and headers below were verified against a full 4 MB (`0x400000` bytes) SPI NOR dump (`dump.bin`) and 64 KB internal BootROM (`brom.bin`).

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

### Unsigned GFH Header Patch (`firmware/tools/mk_gfh.py`)
`EXT_BOOTLOADER` validates the main ROM GFH header at `0x1000A000` without checking a signature (`sig_type=0`):
- `0x00`: `"MMM\x01"` + GFH `FILE_INFO` (`"FILE_INFO"` at `0x08`)
- `0x17`: `sig_type = 0x00`
- `0x1C`: `load_addr = 0x1000A000` (little-endian `uint32`)
- `0x20`: `file_len` (little-endian `uint32`, total bytes including `0x5B0`-byte header)
- Execution starts at `0x1000A000 + 0x5B0 = 0x1000A5B0`.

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
