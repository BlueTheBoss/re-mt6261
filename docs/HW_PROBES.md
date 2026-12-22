# HW probe list — Lava A3 (run with device in hand)

> **Status note (2026-12-13):** several results below predate the RE2
> consolidation. Current: camera `cam10` redesigned, FM power corrected to
> VCAMA, SD DMA deltas applied (RE2 sddma), `MP33_004` answered (absent
> from FTL). Where this file and `docs/reports/RE2_CONSOLIDATION.md`
> disagree, RE2 wins.

Status: probe firmware = normal flash build (`fw_flash_gfh.bin`, payload
0x9E24 at calibration build; recompute after rebuild) with extra USB-console commands. Flash via flasher `[5]`
(power off, hold `0`/`*` while plugging in), boot normally, then open
the console (`python3 serial_mon.py` or any tty on `/dev/ttyACM*`).

Console commands: `i` diag · `v` VBAT+AUX0–15 · `k` keypad regs ·
`l` KPLED toggle · `log` OS log · `p<hexaddr>` peek32 ·
`w<hexaddr>=<hexval>` poke32 (careful!) · `scan` I2C scan ·
`cam9` camera ID probe · `vb0|vb1` vibrator LDO · `sd` SD init rerun ·
`t` torch toggle · `n` NOR-pool peek.

For each probe: record the exact output and paste it back.

## P0 — Sanity + panel (30 s)
- `i` → record whole DIAG line + debug dump (ISINK C00/C10/C20, LCD_RDID).
  Panel expected: ST7735S ID `89F0` or GC9106 `9108`. Note screen variant
  (MADCTL D0 vs D8 is strap-selected — not directly visible).

## P1 — I2C scan (GPIO43/44, HW-controller pins, bitbang probe)
- `scan` → record ACK address list.
- Expected ACKs: camera at `0x40` **iff populated**. FM is internal
  (no ACK expected). Any other ACK = unknown device, report it.
- **Result (2026-12-08):** no ACKs anywhere (bitbang + HW `scanhw`).

## P2 — Camera ID probe
- `cam9` → prints I2C1 (43/44) and SCCB (30/27) results for slave `0x40`.
- GC6133: reg `F0` = `BA`. GC6153: `F0:F1` = `6153`. Both NACK = no
  camera populated (or SCCB on other pins — report as-is).
- **Result (2026-12-08):** attempts A/B identical garbage for correct
  slave `0x80` and wrong-slave control `0x82` (`STA=0001`, pops
  `00E1`). Pins 27/28/30 idle low; PULLEN bits for 27/28 do not
  latch (no internal pullup on SCCB pins) — bus unusable without
  board-level pulls. Camera verdict: not viable on this unit as-is.

## P3 — Headset / AUXADC channels
- `v` three times: (a) nothing plugged, (b) headset plugged in,
  (c) charger unplugged vs plugged (note CHG bit too).
- Record AUX0–15 each time. Headset/ACCDET channel = the one that
  changes only with (b). (DZ09 predicts ch5 — unproven in stock.)

## P4 — GPIO idle levels
- `pA0020400` (DIN0), `pA0020410` (DIN1) with nothing pressed.
- Note definite 1/0 pins (loaded) vs floating (often reads 0 or 1
  consistently on this board — record raw words, analysis offline).

## P5 — Vibrator (motor may run while `vb1` active)
- `pA07001B0` (read VIBR_CON0), then `vb1` → feel/hear motor? watch
  `pA07001B0` again, then `vb0` → stops?
- Report: vibrates or not, any sound/heat. Short bursts only.

## P6 — SD card (insert microSD first)
- `sd` → record result line (`present/mounted/sdhc/err`) + following
  `log` output (SDCFG/SDIO/CMD0-fail STA values).

## P7 — AFE base disambiguation (both bases appear in stock)
- `p82CE0000`, `p82CD0000`, `p82CE0210`, `p82CD0210`
- Floating/unmapped bus typically returns `FFFFFFFF`; the real AFE
  returns sane register values (often 0 before audio init).

## P8 — BTIF idle state
- `pA00B0014` (STATUS), `pA00B0004` (CTRL). BT off at boot → expect 0s.

## P10 — NOR write probe (settings pool, `make NOR_WRITE=1`)

The driver links without extra SRAM (it runs from PSRAM `.psram_text`),
so: `make -C firmware NOR_WRITE=1`, flash, and via the USB console erase
`0x2B2000` (a settings-pool sector, NOT the live A/B slots at
`0x2B0000/0x2B1000`), program a known pattern, then read it back with
`nor 2B2000 100`. PASS = readback equals the pattern and the phone still
boots/saves settings. Also re-run `make -C firmware test-cfg` on the host
(slot logic is already covered).

## P11 — SD write probe (CMD24 / rename / format)

With a **scratch** card (writes are destructive): flash the default image,
then in Files use Rename on a test file, Save Log, and Delete; in Settings
run Format SD. PASS = the listing changes as expected and PIO reads still
work afterwards (`sdsec 0`). `sd_write_sector` is a datasheet
transcription, so this is the first real verdict.
- **Result (2026-12-22): PASS on the daily-use card** (no scratch card
  needed — writes only ever allocate free clusters). Console probe
  `sdwtest` (create → readback-compare → raw sector write/readback →
  delete on its own `WRTEST.BIN`) passes every stage; Save Log +
  alarm/auth/app-order saves share the same `sd_create_file` path.
  Bugs found & fixed along the way: (1) write pre-wait masked
  `SDC_STA & 0x8001` — bit 15 is a permanent status bit (live value
  `0x00008000` at idle), so every write timed out pre-CMD24; busy is
  bit 0 only. (2) Back-to-back CMD24/CMD17 can time out while the
  card is still programming past `SDCBUSY` clear — response budget
  10→100 ms in `sdc_cmd`, whole-sector retry ×3 in `sd_write_sector`,
  entry busy-wait 250 ms (recovered failures still log `SDW c24 fail`
  / `SDDMA c17 fail` occasionally; PIO fallback + retry make them
  harmless). (3) The probe itself crashed the device: its deep call
  chain on the 1 KB USB task stack overflowed — `sd_file_t`/`sd_slot_t`/
  `fat_lfn_t` moved to `.psram_bss` statics (USB HWM now 31w spare).
  Format SD still not exercised on HW (destructive; dispatch is the
  same sector-write layer now proven).

## P12 — Bluetooth bring-up (session 2026-12-22)

Live findings on `fw_flash_gfh.bin` (hash 41f5586):

- **Power/clock sequence matches stock.** Fernly's gate map (`BT_26M`=0x200,
  `BT_BUS`=0x2000, `BT_ARM7`=0x8000, `BTIF` CTL2 bit1) matches `btif_init`;
  stock power fn `0x1032B3B4` (ALICE_2 decomp) does exactly `[0xA0010320]=0xA200`,
  `[0xA0180804]|=0x44`, counter wait, `[0xA0010328]=2`. Baseline CTL0 `0xFF7E`
  → post-init `0x5D7E`, TOPSM `0x2244`, BTIF clock on.
- **TX FIFO never drains → BT core is not executing.** After init, BTIF TX
  accepts ~2 KB (STATUS `0x0060` → `0x0020` when full) and stays full for
  60+ s. No byte has ever appeared in RX (STATUS bit0), for HCI Reset
  (`0C03`), Read BD_ADDR (`1009`), Read Local Name (`0C14`), or the first
  `FCC4` patch chunk (framing verified against RE2 btaudio A4).
- **BT-internal memory at `0xF00xxxxx` is not backed.** Stock writes host
  flags at `[0xF00946E4/46E5/4711]`; our writes there (and at `0xF00AD4C0/600`)
  read back unstable garbage and do not stick → core bus/power not running.
- BTIF regs observed post-init: `+0x48=1 +0x4C=3 +0x54=0x40 +0x60=0x5A
  +0x64=1 +0x68=0x12`; stock code pulses `+0x64` 1→0→(100)→1
  (`0x1031182A`); manual pulse had no effect on STATUS/RX.
- Console note: `rd <addr> 4` takes the legacy 32-bit path and can wedge the
  USB console after heavy SD/BT traffic; use 16-bit reads (`rd <addr> 2`).

**Next step:** find what starts the BT CPU (reset release / power domain /
ROM boot handshake) before HCI work can continue.

## What needs the physical device (status)

- **Next HW session:** SD CMD17 retest (`sd` console command with
  microSD inserted) after the static pass in STOCK_RE §14.2-P6 —
  DONE (2026-12-08): PIO path verified end-to-end (mount, div=32
  clock trial chosen by sig verify, sector 0/MBR read back via
  `sdsec`). DMA path remains parked (see STOCK_RE §14.2-P6).
  Scheduler wedge: DONE — shipped default-ON (`SCHEDULER.md`);
  retest only on regression.
- **Parked:** camera `cam10` diagnostic (flash + `cam10` runs;
  resume plan in STOCK_RE §14.2 camera entry).
- **Verification only (implementation is static):** HW I²C driver,
  FM FSPI, music/AFE (`0x82CD0000`), BTIF/BT stack — device needed
  only to test finished drivers. (HAL drivers remain linked in
  `FLASH_SRCS`; only their UI pages were deleted.)
- **Never needs the device:** GSM RE/transcription, documentation.

## Safety bounds
- All probes read-only except: `vb1` (motor LDO, short bursts),
  `scan`/`cam9` (bus traffic on camera/I2C pins — normal operation),
  `w` poke (only use addresses from this list; never poke PMU/RTC
  power registers casually), `l` (keypad LED harmless).
- Never poke: `0xA071xxxx` (RTC), `0xA0700A80+` (STRUP), `0xA0510000`
  (EMI_REMAP) unless explicitly instructed here.

## Optional (skip unless curious)
- Keypad spot-check: press each key, `k` after each — compare MEM bits
  against docs/STOCK_RE.md §5.2 map.
- `p82CE0000` vs `p82CD0000` after playing a beep (`aud` in older
  builds) — AFE regs wake up; not needed for P7.
