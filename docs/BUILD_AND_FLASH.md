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
make -C firmware check && make -C firmware all
make -C simulator clean run
```

Outputs in `firmware/build/`:
- `fw_ram.bin` — SRAM executable linked at `0x70008800` (must stay within 10 KB / `0x70008800..0x7000B000`)
- `fw_flash.bin` — XIP binary linked at `0x1000A5B0`
- `fw_flash_gfh.bin` — XIP binary wrapped with the `0x5B0`-byte unsigned GFH header from `dump.bin` (tracked at the repo root; `mk_gfh.py` validates the stock magic, load address, jump offset, and payload entry before writing). Default build = scheduler ON
- `fw_superloop_gfh.bin` — pre-scheduler superloop fallback (same sources, no `ENABLE_SCHEDULER`)
- `fw_ram_sched.bin` — RAM scheduler test image (HB+USB tasks, `boot/ram.ld`)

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
- `[8]` Self-update the running custom firmware over USB
- `[9]` Query the running version and play a short 440 Hz PCM probe

Sanity check without hardware:

```bash
python3 lava_flasher.py --check
```

This now verifies that `fw_ram.bin` was linked below the `0x7000B000` SYSRAM ceiling (`_stack_top` read from `fw_ram.elf`), that at least 200 bytes remain between `_bss_end`/`.noinit_end` and the stack top (runtime high-water mark is tracked in `.noinit` and reported via `i`), that the build is newer than its sources/linker script, that `fw_flash_gfh.bin` has a valid GFH header and branch entry, and that `dump.bin` really is a Lava A3 4 MB dump.

While a task is running, `x` cancels it (SIGTERM, then SIGKILL, of the whole `start_new_session` child group). Pressing `q` during a flash also cancels and joins the worker before exiting, so `mtk_dump` cannot keep erasing or writing in the background.

## 6. USB Debug Consoles (`lava_dbg.py` & `serial_mon.py`)

For normal `fw_flash_gfh.bin` work, use [lava_dbg.py](../lava_dbg.py) (v2 protocol). It prefers `/dev/ttyACM*` and falls back to the MT6261 bulk USB interface when the CDC tty is unavailable:

```bash
python3 lava_dbg.py ver
python3 lava_dbg.py diag
python3 lava_dbg.py timesync                 # sync date, time, and UTC offset
python3 lava_dbg.py sync-watch               # auto-sync whenever USB connects
python3 lava_dbg.py sd put file.json FILE.JS # upload a file to /SD
python3 lava_dbg.py raw "btpatch reset"      # send any raw v2 console command
```

### Self-update over USB (`fwup`)

Once a build with the self-update path is running on the phone, code changes no
longer need the flasher: the running firmware receives the new image over USB,
rewrites its own NOR slot and resets.

```bash
python3 lava_dbg.py --yes fwup firmware/build/fw_flash_gfh.bin
python3 lava_dbg.py --yes fwup firmware/build/fw_flash_gfh.bin --no-apply  # stage only
```

`fwup` sends the GFH image in 16 KB chunks (`fwraw <off> <len> <fnv> <total>`:
raw USB capture straight into a PSRAM staging buffer, FNV-checked per chunk and
retried on mismatch), then `fwapply <len> <fnv>` validates the staged GFH header,
backs up the running image, erases/programs/verifies the slot
(`0x00A000..0x1FC000`) from PSRAM with IRQ+FIQ masked, and resets. The phone
shows a FIRMWARE UPDATE progress card during the upload and
UPDATING / DO NOT POWER OFF while writing (USB is dead during the write; the
phone reboots itself when done, in a few seconds). A failed write restores the
previous image; if everything fails, `lava_flasher.py` recovers the phone.

The current image is larger than the staging buffer in older builds that
only accept 512 KiB. Those builds require the interactive flasher for the
first upgrade. The current device and host updater accept up to 576 KiB.

Console probes for the write path: `fwtest <sector>` erases, programs, verifies
and restores one spare 4 KB sector; `fwsafe <base>` runs the same apply routine
in the same IRQ-off context against a spare region and prints a status bitmask.

For SRAM bring-up (`fw_ram.bin`), because `mtk_dump` detaches the kernel serial driver when connecting to `0e8d:0003`, [serial_mon.py](../serial_mon.py) waits for `mtk_dump` to hand off and then attaches directly via `libusb-1.0` (`EP IN 0x81`, `EP OUT 0x01`):Terminal 1:
```bash
python3 serial_mon.py
```

Terminal 2: launch `python3 lava_flasher.py` and press `[2]`.

Interactive commands over USB (`Ctrl-]` to exit monitor). Current firmware implements:

- `i` — diagnostics: previous-boot stage/run/create masks, current stage, run mask, `SCH=` field (hardcoded 0 — use RUN/TICK), KPLED, software tick, battery `mV`, charger, live `RTC_BBPU`, previous crash `LR/PC/SPSR/SP`, plus USB counters (`FADDR`, EP0/TX/RX counts)
- `v` — `VBAT` raw + calibrated `mV` + charger flag, then all 16 AUXADC channels
- `k` — keypad registers (`KPD_STATUS`, `KPD_MEM1..5`)
- `l` — toggle keypad backlight LED (`PMU_KPLED_CON0`)
- `log` — dump the in-RAM OS log (`os_log_dump_usb`)
- `p<HEX_ADDR>` — peek a 32-bit MMIO register (e.g. `pA0710000` for `RTC_BBPU`, `pA0700A28` for `PMIC_CTRL10`)

The phone also prints `[BOOT] <stage>` lines over USB at each boot checkpoint and
`CHG=0/1` on charger edges. Keypad presses are logged as `KPD <key> dn|up`.

> **RAM-test tip:** if flash-boot USB enumeration fails, boot `fw_ram.bin` with `[2]`
> instead — BROM/simple_da has already enumerated USB before jumping to SRAM, so the
> EP1 console and the `i/v/k/l/log/p` commands work there for live register probing
> (e.g. `pA0710000` = `RTC_BBPU`) even when the flash image cannot enumerate yet.
