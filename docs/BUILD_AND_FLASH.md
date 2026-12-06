# Building, RAM-Testing, and Flashing

## 1. Prerequisites (Arch Linux)

Install the bare-metal ARM toolchain and `libusb`:

```bash
sudo pacman -S arm-none-eabi-gcc arm-none-eabi-binutils libusb
```

Add the udev rule so MediaTek BootROM (`0e8d:0003`) is accessible without `root`:

```bash
echo 'SUBSYSTEM=="usb", ATTR{idVendor}=="0e8d", ATTR{idProduct}=="0003", MODE="0666"' | \
  sudo tee /etc/udev/rules.d/80-spd-mtk.rules
sudo udevadm control --reload-rules && sudo udevadm trigger
```

## 2. Build `mediatek_flash`

The upstream tool is vendored under `mediatek_flash/` (tracked in this repository). To rebuild it:

```bash
make -C mediatek_flash
make -C mediatek_flash/payload TOOLCHAIN=arm-none-eabi EXTRA_CFLAGS="-fno-jump-tables"
```

This produces `mediatek_flash/mtk_dump` and `mediatek_flash/payload/payload.bin`. The `TOOLCHAIN=arm-none-eabi` argument is required; without it the Makefile falls back to the host `cc` and an empty `objcopy` command.

## 3. Build Custom Firmware

```bash
make -C firmware clean && make -C firmware
```

Outputs in `firmware/build/`:
- `fw_ram.bin` — SRAM executable linked at `0x70008800` (must stay within 10 KB / `0x70008800..0x7000B000`)
- `fw_flash.bin` — XIP binary linked at `0x1000A5B0`
- `fw_flash_gfh.bin` — XIP binary wrapped with the `0x5B0`-byte unsigned GFH header from `dump.bin` (tracked at the repo root; `mk_gfh.py` validates the stock magic, load address, jump offset, and payload entry before writing)

## 4. Backup Stock Flash First

Before testing flash writes, dump all 4 MB (`0x400000` bytes) via BROM (`hold 0 or *` while plugging in the powered-off phone):

```bash
./mediatek_flash/mtk_dump --wait 30 connect simple_da mediatek_flash/payload/payload.bin 0x70008000 \
  read_flash 0x0 0x400000 dump.bin
```

Or use **`[4] Backup Full 4 MB Flash`** inside `lava_flasher.py`.

## 5. Interactive TUI (`lava_flasher.py`)

```bash
python3 lava_flasher.py
```

Menu options:
- `[1]` Build `fw_ram.bin` and `fw_flash_gfh.bin`
- `[2]` Upload and execute `fw_ram.bin` in SRAM at `0x70008800` (**no flash writes**)
- `[3]` Probe SPI flash ID (`flash_id`)
- `[4]` Timestamped 4 MB full backup
- `[5]` Flash `fw_flash_gfh.bin` to `0x00A000` and verify byte-for-byte readback
- `[6]` Quick stock restore (`0x00A000` + length tracked in `.last_flash_len`) and verify
- `[7]` Full 4 MB stock restore from `dump.bin` and verify

Sanity check without hardware:

```bash
python3 lava_flasher.py --check
```

This now verifies that `fw_ram.bin` was linked below the `0x7000B000` SYSRAM ceiling (`_stack_top` read from `fw_ram.elf`), that at least 200 bytes remain between `_bss_end`/`.noinit_end` and the stack top (runtime high-water mark is tracked in `.noinit` and reported via `i`), that the build is newer than its sources/linker script, that `fw_flash_gfh.bin` has a valid GFH header and branch entry, and that `dump.bin` really is a Lava A3 4 MB dump.

While a task is running, `x` cancels it (SIGTERM, then SIGKILL, of the whole `start_new_session` child group). Pressing `q` during a flash also cancels and joins the worker before exiting, so `mtk_dump` cannot keep erasing or writing in the background.

## 6. USB Debug Console (`serial_mon.py`)

Because `mtk_dump` detaches the kernel serial driver when connecting to `0e8d:0003`, [serial_mon.py](../serial_mon.py) waits for `mtk_dump` to hand off and then attaches directly via `libusb-1.0` (`EP IN 0x81`, `EP OUT 0x01`):

Terminal 1:
```bash
python3 serial_mon.py
```

Terminal 2: launch `python3 lava_flasher.py` and press `[2]`.

Interactive commands over USB (`Ctrl-]` to exit monitor):
- `i` — print clocks, GPIO `MODE4..6`/`DIR1`/`DIN1`, detected panel, `DMA_TO`, LCD controller/IOCFG/DRV1 regs, ISINK `C00/C10/C20`, keypad state, measured CPU MHz and MPLL multiplier
- `o0..o4` — live MPLL/CPU clock: `o0` = 26 MHz XTAL, `o1` = ×5, `o2` = ×6 (stock BL1), `o3` = ×7, `o4` = ×8 (validated max, boot default)
- `t` — benchmark (re-measure MHz, time a PIO clear and a full UI repaint)
- `C` — toggle the SPI-NOR AHB cache
- `D0` / `D1` — disable / enable the LCD DMA blitter
- `I` — read LCD panel registers (`0x04` 4 bytes, `0x0A` 2 bytes, `0x09` 4 bytes)
- `b` — toggle LCD backlight (all three stock ISINK channels)
- `B` — light `C00`, `C10`, `C20` one at a time (identifies the LCD channel)
- `s` / `c` — force re-init as ST7735S / GC9106
- `l` — toggle keypad backlight LED
- `k` — print keypad controller registers (`KPD_STATUS`, `KPD_MEM1..5`)
- `d` — dump all `GPIO_MODE0..6`, `DIR0..1`, `DIN0..1`
- `r` / `g` / `w` — fill LCD solid Red / Green / White (DMA with PIO fallback)
- `P` — fill LCD solid Blue via CPU PIO (`LCD_SIF_DATA`)
- `D` — probe `LCD_START = 0x8000` DMA transfer from SYSRAM and XIP (`0x10000000`)
- `M` / `m<HEX>` — sweep `LCD_SIF_CON` modes reading `0x04`, or write `LCD_SIF_CON` directly (e.g. `m0818`)
- `p<HEX_ADDR>` — peek 32-bit MMIO register (e.g. `pA0020C40`)
