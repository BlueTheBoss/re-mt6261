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

## P10 — NOR settings write path (current status)

The settings A/B pool is `0x1FC000–0x200000` below the Winbond PSL boundary;
`NOR_POOL_OFF` is `0x1FC000`. Flash images default to NOR writes enabled, and
the settings save path and `nortest` were hardware-verified in the prior bring-up
session. The `nortest` implementation backs up and restores scratch sector
`NOR_POOL_OFF + 0x3000` (`0x1FF000`), outside the live A/B slots. The historical
`0x2B2000` address previously printed in this section was wrong and must not be
used. Re-run destructive NOR probes only against the documented scratch sector
with a known-good backup and explicit need; `make -C firmware test-cfg` covers
the host-side slot logic without hardware writes.

## P11 — SD write status (CMD24 / rename / format)

- **Current owner confirmation (2026-12-23): ordinary SD file writes work.**
  The connected card is not spare; do not repeat `sdwtest`, raw-sector
  writes, or Format SD on it. The historical `sdwtest` notes below record
  earlier bring-up evidence, not permission to run another destructive probe.
  Save Log and alarm/auth/app-order saves share the same `sd_create_file`
  path. Format SD remains unverified in the current pass.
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

- **BT subsystem block `0xA3300000` responds** (read-only probe,
  2026-12-23, 16-bit reads): `0xA3300000=8B00`, `0xA3300004=8A00`,
  `0xA3300008=6261` (platform id - matches stock's hardcoded 0x6261),
  `0xA330000C=C003`, `0xA3310000=0102`, `0xA3330000=0000`,
  `0xA3360000..4=07B0` (RF config), `0xA33A0000=0000`. No documented
  semantics found yet; no writes attempted (a wrong write could hang the
  AP bus, which needs a battery pull).
- **GDMA ring pair already tried:** ids `0x55CB/0x55CC` (cap 132, DMA ch
  15/16) were configured in earlier bring-up and did not wake the core;
  the BTIF init in `btif.c` already matches the stock sequence in
  `docs/reports/re2-artifacts/btaudio/REPORT.md` §A2.

- **MT6261 SDK reference found** (2026-12-23, Wiz-IO framework): its
  working BT driver (`hal_bt.c`) clears TOPSM RM_PWR_CON1 bits
  `PWR_RESET|PWR_REQ_EN|PWR_ON` (0x2000|0x40|0x04) before enabling clocks;
  our boot had `0xA0180804=0x2244` (reset asserted). `btif_init` now
  matches (`0x244` after init). BT core still silent (`sta=0060`,
  `rxtot=0`, `BTEV rc=-1`). The same SDK ships `dsp_data.c`,
  `inc_dpram.h` and `hal_afe.c` - useful references for the DSP item.
- **Stock power-on path fully traced** (2026-12-23): ALICE_2
  `0x102BE54C` waits, calls `0x1032B3A0(0, 0xCA)` -> stores the BT module
  id at `0xF0057972` and calls the BTIF init `0x10028700`; the clock
  writes are in `0x1032B3B4` (`0xA200` / `|=0x44` / `[0xA0010328]=2`).
  All of it is already implemented in `btif.c` - there is no AP-side
  reset-release or ROM-handshake register left to apply.

**Next step:** find what starts the BT CPU (reset release / power domain /
ROM boot handshake) before HCI work can continue - not present in the AP
images; needs BT-core-level documentation or a stock bus capture.

## P13 — LCD DMA bring-up (session 2026-12-22) — PARKED

- Probe `lcddma [0..7|8]` (`hal/lcd.c lcd_probe_dma`): 32x32 red/green/
  blue/white quadrant square from a known buffer; mode 8 draws a 4x3
  matrix of 12 register/source variants in one shot. Probe restores the
  ROI engine + SIF state afterwards, so PIO keeps working.
- **Engine runs:** every mode returns rc=0, no timeouts, `LCD_STA`
  BUSY asserts and clears. But **all 12 variants render garbled**
  (single-colour blocks + noise; EN0-off variant black). Byte-swapped
  source twins also fail, so neither register bits nor the obvious
  byte-order hypothesis explain it.
- **Exact stock config recovered** from the stock LCD driver in the
  ALICE_2 decomp (`0x102A9342-0x102A93C4`, base `0xA0450080`):
  `ROI_CTRL` ends `0x80000050`, `ROI_OFFSET`/`LAYER0_OFFSET`
  `0x02000200`, `ROI_SIZE`/`LAYER0_SIZE` `0x014000F0`, `LAYER0_CTRL`
  bit20 set (masks: clear low byte/0x100/0x4000/0x8000/0x3800/0x10000/
  0xF<<20). `LAYER0_SRC`/`PITCH`/`START` writes dispatch through a
  runtime vtable (`[0xF01099F4]`), so they are not statically
  recoverable; the LCD driver proper lives in the primary image, which
  is ALICE-compressed with a preset-dict scheme not yet decoded here.
- **Exact stock sequence now transcribed** from the plaintext primary
  image (dump.bin VA `0x1001CA60`, Thumb): `START=1/0, INTEN=0,
  FREERUN=0, ROI_CTRL=0, interface_init, START=1/0, ROI_CTRL=(x&0xFDFFFF00)|0x11,
  CMD/DATA_ADDR=0xA0450F80/90, window via driver vtable, ROI_CTRL|=0x80000000,
  ROI_CTRL=(x&0xFDFFFF00)|0x11, ROI_OFFSET=LAYER0_OFFSET=0x04000400,
  ROI_SIZE=LAYER0_SIZE=(h<<16)|w, LAYER0_CTRL|=1<<20, LAYER0_SRC=src,
  PITCH=w*2`, then polls `LCD_STA` bit0 (timeout 1000 units -> error 6).
  Note: `LAYER0_CTRL |= 0x04000400<<10` is how stock produces bit20.
- Replicating that order on device still garbles, and byte-swapped
  source, zeroed offsets, and `CLRDPT=5<<20` all fail differently
  (CLRDPT changes the output => the field is live; best case showed
  white/grey, not the source pattern).
- **Suspects left:** the LCD DMA master's view of the PSRAM source
  address, the driver vtable window call ordering (window is sent
  *after* the ROI config in stock, before ours), and SIF data-path
  config from stock's interface init. Needs a stock runtime capture or
  the vtable targets - parked.

## P14 — Audio DSP bring-up (session 2026-12-22)

- **The DSP handshake now PASSES on device** (`auddsp b` → `rc=0 boot=1
  d74=5555/6666`): the DSP ROM acks `0x5555`, receives the island
  C02/C03 PM24 segments and completes both `0x8888` handshake acks. The
  old "phase-1 timeout" status in the README no longer reproduces on
  the current build.
- **Still no sound:** `audsine 440 2000` streams 32,000 samples
  (`dsp=1/0`) but is inaudible and the DSP cursor (`0x82207E10`) stays
  `0000`; mailbox geometry (`off/len/bank`) is never written by the DSP
  (`geom=0` → default window used). So the DSP boots but does not run
  the PCM-processing firmware / never publishes its sink geometry.
- DSP program memory is not host-inspectable: reads at `0x82000000+`
  (PM) return 0 even where the patch was written; `0x82100000` (DM)
  returns content.
- **Boot-mode sweep (1..15) identical:** every `auddsp <mode>` returns
  `rc=0 boot=1` with the same zero mailbox (`off/len/bnk/cur` all 0), so
  the mode does not select a PCM-capable firmware variant.
- **DPRAM bank-0 scan (64 KB via md batch):** ~26k non-zero words,
  contents mirrored every `0x8000`, concentrated in
  `0x82200800-0x82207FBE` (DSP firmware data structures). Values are
  STATIC over an 8 s re-read (`0x82200800=153F`,
  `0x82207B14=8000`, `0x82207C50=2E80` unchanged) -- a loaded image,
  not a live ring; the PCM mailbox at `0x82207E6C..` stays zero.
- DSP liveness itself is real: the `0x8888` boot-flag ack is written
  fresh on every handshake (we clear it first).
- **Island loader transcribed** (primary `0x1005B8A0`, plaintext in
  dump.bin): writes `BOOT_CTRL=(1<<selector)|0x8000`, waits `BOOT_FLAG
  == 0x8888` then clears it, then expands resource descriptors into DS
  P RAM banks 4 (`0x82040000`), 3 (`0x82100000`) and 6 (`0x82200000`)
  for selectors `0xFF`, `0x18` and the caller's selector; completion
  handshake clears `u16[0x82207E76]`, sets `u16[0x83030008]=1`, polls
  again and stores the selector to `[0xF009548C]`. Descriptor lookup is
  `0x10030780(selector) -> {dest, src, len}` filled by `0x100465CC`
  from per-selector tables (`0x1006ADEC` 0xFF, `0x1006AB74` 0x18,
  `0x10069794` 5, `0x1006E620` 7, `0x10077184` 0x19, `0x10072AE8`
  general) with a flash read via `0x10045428`.
- **Resource tables decoded** (offline emulation of the stock
  descriptor reader + decompressor under Unicorn: `0x100465CC` →
  `0x10045428` → `0x10047720`, with the runtime vtable thunks at
  `0x1003A104`/`0x1003A110` stubbed): every indirect selector decodes
  to exactly its declared length with the decoder's own success
  status - selector 5 → 15855 B, 7 → 20364 B, `0x19` → 438 B, general
  → 24990 B. The blobs are not zlib/deflate/bz2/LZMA: MTK's own codec.
- **Selector-5 firmware set now loaded** by the in-tree handshake
  (`hal/dsp_island_data.h`): bank 4 @ `0xC00` words, bank 6 @
  `0x82262800` (1028 B Island-A chunk), bank 3 @ `0x82130400`
  (5862 B) - the three loads the stock loader performs for selector
  5. The DSP acks the boot, but the **PCM mailbox still stays zero**
  (`auddsp 5` → `off/len/bnk/cur` all 0) and `audsine` stays silent,
  so the firmware segments alone are not the missing piece.
- **Stock DSP interface init transcribed** (`0xF026B8DA`): caches the
  mailbox pointer `0x82207CEC` in a RAM struct and writes DPRAM config
  (`0x82207DF4/F8=0x5F`, `0x82207CAA=0x0E`, `0x82207AEC=0x8000`,
  `0x82207B14=0x8000`, `0x82CA000C |= 0x70`); replaying the remaining
  ones by hand did not wake the mailbox either.
- **DSP-execution check** (2026-12-23): `dspprobe 5` (cold boot, hash-scan
  bank 0, selector-5 boot, diff) shows no DSP-written mailbox words - the
  only changes are mirrored random blocks and single-bit drifts in
  `0x82207Fxx`, i.e. unstable/aliased memory, not firmware init. The
  loaded firmware does not initialize anything visible in DPRAM.
- **DSP ISA first structure pass** (2026-12-23): the 69-word kernel
  segment repeats a 5-word block 9 times -
  `90D707 54EE19 <7xExYY> 54EF18 73E714` - where only the third word
  varies (`70EF11/71EF19/70EE19/71EF11/70EF10/...`), i.e. a repeated
  prologue with immediate operands. Mid-segment data-like words
  (`8A9CB0`, `C138B4`, `D0E735`, ...) suggest mixed code/data. Full
  ISA decode (opcode fields, operand encoding) needs a dedicated
  session; no public MT6261 DSP ISA documentation exists. The nine
  varying immediates (group start word index): 0:70EF11, 5:71EF19,
  18:71EF19, 23:70EF11, 28:70EF19, 33:71EF11, 54:70EE19, 59:71EE19,
  64:70EF10 - candidate opcode/operand fields are bits 20 and 3:0.
  The kernel prologue pattern does NOT recur in the 5285-word selector-5
  firmware (0 matches), so it is not a generic function marker; the most
  common high bytes across the corpus are 0xD0 (422x) and 0x90 (421x),
  consistent with common opcode classes.
- **No DDID_PCM(=31) load path exists** (2026-12-23, full sweep of the
  plaintext primary + pointer scans): dispatch A handles 0xFF/5/7/0x18/0x19
  and 0x1771-0x1773, dispatch B handles 5/7/30/0x1771-0x1773; the five
  stock island-loader callers pass 0, 5, 25 and 6001 (alice2 5/0,
  secmain 25/6001). Selector 31 has no handler and would NULL-deref in
  0x100465CC. The DDID id mapping is an SDK-header claim with no
  implementation in this build. Untested real selector left: 25 (0x19,
  438 B @ 0xC00 bank 4).
- **SDK DSP data verified against ours** (2026-12-23, `dsp_data.c`):
  its `HDR_Audio[5073]` and `HDR_Kernel[207]` are byte-identical to our
  always-loaded `0x18`/`0xFF` segments, and all 110 `DSP_INIT_DATA`
  address/value entries (incl. mailbox-area `0x7C6A/0x7C78/0x7C7A`)
  are already covered by `dsp_cold_init_tbl` + the explicit cold-boot
  writes. No DSP init step is missing - the firmware still never polls
  the PCM control word.
- **Selector ids are DDID firmware-module ids** (MT6261 SDK
  `inc_dsp_ram.h`, 2026-12-23): `DDID_PCM=31`, `DDID_AAC=5`,
  `DDID_WAVETABLE=3`, `DDID_EES/AEC/NR=7`, `DDID_I2S=25 (0x19)`,
  `DDID_Internal_Header_Kernal=255 (0xFF)`, `DDID_AudioHeader=24 (0x18)`,
  `DDID_SPH_TCH_1..3=6001..6003` (matching the loader's `0x1771`
  dispatch). The DSP firmware is a set of dynamically downloaded
  modules (`DSP_DynamicDownload(dsp_fw_id)`), with DM table pages 5/6
  (`DSP_AUDIO_DM_TABLE_PAGE1/2`) matching our bank-6 writes. Selector 5
  is the AAC/music module - loading it is correct for playback, yet the
  DSP still never starts the PCM service.
- **DSP-side mailbox search** (2026-12-23): the mailbox addresses
  (`0x82207E6C/6E/70`, `0x7C40/58/5A`, `0x7CF4`, `0x7E50` as DSP word
  offsets `0x3F36/3F30/3E7A/3E20/3E2C/3E2D/3F28`) appear as literals in
  NONE of the loaded segments (0xFF, 0x18, sel5 bank 4/6/3) - the
  firmware references the mailbox indirectly or the init is elsewhere.
- **BT TX-drain probe** (2026-12-23): 20 x 12 B HCI writes all return
  `rc=0` with TX-ready staying set (the interface accepts 240 B without
  backpressure) while `rxtot=0` - the BT core consumes/accepts traffic
  but never responds. Stock's DMA ring pair (ids `0x55CB/0x55CC`,
  cap 132) is not replicated in our polled transport; that ring may be
  what the core's ROM waits for.
- **Geometry pre-load tried**: poking off/len/bank (`0x82207E6C/6E/70`)
  before the boot makes `auddsp` report `geom=1`, but the DSP still does
  not consume samples; command bits `0x82207C58/5A` stay latched and are
  never acked.
- **Selector 7 also tried** (2026-12-23): the loader path for selector 7
  (bank 4 @ `0x460` main firmware, bank 3 @ `0x400` table) was decoded and
  loaded the same way. The mailbox still stays zero and `audsine` stays
  silent, so loading a different caller selector is not sufficient
  either. The remaining gap is the start/geometry protocol between the
  AP driver (`PcmSink`) and the DSP firmware - the DSP never publishes
  `0x82207E6C..` geometry, and the AP-side mailbox poke
  (`0xF02CD60C`) is only flow-control nibbles on `0x82207C58/5A`,
  not a start command.
- **Selector 25 HW probe** (2026-12-23, diagnostic build `f49ee54`):
  `auddsp25` completes cold boot and handshake (`cold=0 handshake=1`),
  but reports `PCM_CTRL=0`, `off/len/bank/cursor=0`, and zeroed AP mailbox
  words. A binary dump of DPRAM bank 0 words `0x3E00..0x3FFF` (covering
  byte addresses `0x7C00..0x7FFF`) has a host-verified CRC. Compared with
  selector 5, only 23 bytes differed and all were in the unstable
  `0x7Fxx` region; the PCM mailbox remained unchanged. Selector 25 does
  not start the PCM service, so further selector sweeps are not the next
  useful step.
- **Stock AudioHeader open preamble** (2026-12-23, same build): explicitly
  ran selector 24 (`DDID_AudioHeader` / `0x18`) after clearing
  `DP_AUDIO_ASP_COMMON_FLAG_1` at `0x82207E7A`, matching the SDK's
  `ClearDSPAudioCommonFlag()` -> `DSP_DynamicDownload(DDID_AudioHeader)`
  prefix. Handshake passes, flag reads back zero, and `PCM_CTRL`, geometry,
  cursor, and AP mailbox stay zero. This narrows the missing work to
  `pcmsink_Audio_Dsp_Init()` / boot-time DSP setup, which is not represented
  by the selector call itself.
- **PCM start call was missing from the real playback path** (2026-12-23):
  `audio_pcm_init()` configured the route and playback registers, then polled
  for geometry, but never called the existing `audio_pcm_dsp_start()` that
  requests `INIT` and follows `READY -> START -> RUNNING`. It is now called
  after playback setup and before the geometry poll; `audsine` prints the
  returned control state as `start=` (8 means RUNNING), and Music reports a
  failed start as `DSP ERR`. Self-update completed through `fwraw/fwapply`
  (image FNV `5332A97C`). HW `audsine 440 500` then reported
  `sent=8000 start=1 geom=0 b14=8000`: the request is now issued, but DSP
  control stays at INIT and still does not publish ring geometry. This fixes
  the AP-side omission and confirms the remaining audio blocker is DSP-side
  startup/response, not a missing PCM start request.
- **Phase 3 sibling items (2026-12-23 HW state):** FM chip answers
  (`r62=0x6261` healthy, `FMFINALS pass=11/19`, `FM init=1` with the
  headset in); BT still `sta=0060` with no ACKs. Camera `ID_A/ID_B`
  still `00` (no I2C ACK).
- **FM seek/tune decode + HW result** (2026-12-23, alice2 Thumb):
  - reg 0x65 is the tune register: `freq100k*2 - 0x500` (87.5 MHz =
    0x1D6, 104.0 = 0x370); reg 0x67 mirrors the same encoding (init
    0x1D6 = 87.5 MHz). Stock tune = 0x1033A4F0, caller sets reg61
    bit14 first (0x1033A99C).
  - reg 0x82 = {bits[10:1] chan = freq100k, bits[9:0] raw RSSI};
    RSSI = clamp(floor(v*6/16)+0x71) with 10-bit wrap at 0x27F.
  - measurement regs (0x103CAA38, 8 accumulations averaged):
    0x6C, 0xB4/B5, 0xBC/BD, 0x83/84/85.
  - chip reset pulse 0x102FB554 (reg63 low nibble clear, bit8 pulse,
    wait reg69 bit0 <=200 ms, clear bit8, ack reg69 |= 1); tail
    chip-on 0x103C9E88 (reg61 |= 0x2000, reg67 low10 = 0x1D6,
    reg66 = keep 0x8C00 | 0x2370, reg63 |= 4). reg63 bit8/bit4 stick;
    bit3 (seek start) self-clears. reg69 bit0 = acked event; bit3
    stays set; stock's seek-done bit5 never comes.
  - **CORRECTED 2026-12-23 (tuner WORKS): the earlier "dead tuner" result
  used the wrong trigger bit.** From the public MT6261FM driver
  (MT6250FM_drv.c): reg63 bit0 = TUNE, bit1 = SEEK, bit2 = SCAN
  (bit3 is SCAN_INFO, not seek); poll reg69 bit0 = STC_DONE; status in
  reg64 (bit1 scan done, bit2 seek done, bit3 tune done); channel =
  reg6F[13:4] (freq100k = 640 + chan/2); RSSI = reg6C[9:0] (stereo
  bit12), dB = rssi>511 ? (rssi-1024)*6/16+113 : rssi*6/16+113; reg82
  is the RDS data register. HW: `fmw 65 02D0` (100.0 MHz) + `fmw 63 1`
  gives reg6F=2D01 (exactly 100.0 MHz), reg6C=02F5 (13 dB),
  reg64=000A (tune complete), reg69=0009. The tuner tunes and reports
  RSSI - audio routing to the speaker remains the open part.
- **Proven FM tune procedure** (2026-12-23, HW-verified to 89.1 MHz
  too): (1) ramp-down `reg63 = (cur & 0xFFF0) | 0x100`, wait reg69 bit0,
  ack by writing reg69 |= 1; (2) `reg65 = (cur65 & 0xFC00) |
  ((freq100k-640)<<1)`; (3) `reg63 = (cur63 & ~1) | 1` (TUNE); (4) wait
  reg69 bit0; (5) read `reg6F[13:4]` (freq = 640 + chan/2), `reg6C[9:0]`
  RSSI, `reg64` status; ack reg69. Without the ramp-down a second tune is
  ignored (verified: retune stuck at the first channel until ramp-down
  was added). Tune to 100.0 -> 6F=2D01; to 89.1 -> 6F=1F61.
- **Earlier (wrong-bit) result, kept for the record: the tuner never
  responds.** reg65 and reg67 writes
    stick but the measurement regs show no reproducible frequency
    dependence (875 twice differs as much as 875 vs 950; stable
    fields 6C=0x313, B4=0x1DC, 84=0x75). reg82 chan stays 640
    (64 MHz default). Writes to 0x21/0x70/0x0F never read back.
    The FM RF core needs stock's secmain power/clock/audio-route
    stack (fm_on veneers 0xF035FC1E, 0xF0307FD6/FEC, 0xF03059E8,
    0xF027D42C/D394), which is proprietary. Console: `fmtune <freq100k>`,
    `fmseek <n>` (stock scan loop, fills {rssi,chan,raw} per sample).
- **AP-side mailbox protocol located** (2026-12-23, secmain `PcmSink`
  cluster): the AP never touches `0x82207E0C/6C` (0 occurrences) -
  those are DSP-internal. The AP<->DSP handshake words are shared
  command/status nibbles:
  - `0x82207C58`/`0x82207C5A` (status fn `0xF02CD5D4` reads
    `0x82207C40+0x18/0x1A`; poke fn `0xF02CD60C` writes them),
    `0x82207DCA` (poke/set path), status bits[7:4] at `0x82207C4A`.
  - Poke semantics (`0xF02CD60C`): for 0x58/5A, set = keep upper 12
    bits | `0x0101`, clear = `& 0xFEF0`; for 0xDCA, `(v&~0xF0)+0x10`
    or `&~0xF0` (low/high nibble by arg).
  - Wrappers: `0xF02EC672/67E` status, `0xF02EC6CC/6DA` poke; the
    sequence callers are `0xF02CD390` (stop: status 0/2 then pokes 0),
    `0xF02BFE3E`, `0xF02C6BE6` (open: pokes 1 then expects status 2).
- **HW result of the mailbox test** (2026-12-23): after `auddsp 0` the
  DSP publishes real values: `0x82207C50..56 = 2E80 2F20 2FC0 3100`
  (stable, also after `auddsp 5`). Writing the stock command nibbles
  (`wr 82207C58 2 0101`, `wr 82207C5A 2 0101`) leaves them unchanged
  for seconds - the DSP never consumes or acks them, never publishes
  ring geometry at `0x82207E6C`, and `0x82207E0C` stays 0. So the DSP
  main loop runs (handshake 0x5555 works) but its PCM service is not
  started by any mailbox command we can send; the service gate lives
  in DSP firmware we cannot decode yet.
- **DSP ISA encoding clue from the mailbox refs** (2026-12-23):
  scanning the loaded segments for DPRAM word offsets
  (`(0x82200000+n) -> n/2`) found two PCM_CTRL refs in sel7 only:
  word 2214 `363F06` and word 2228 `253F06` (low 16 bits = 0x3F06 =
  DSP_PCM_CTRL). Reading them as big-endian `{8-bit opcode, 16-bit
  address}` gives op 0x36 / 0x25 @ 0x3F06; the frequent `D03FB1`
  words then decode as op 0xD0 @ 0x3FB1, `D03F15` as op 0xD0 @
  0x3F15 - a consistent memory-op family. So DSP data space puts
  DPRAM at address 0 (word-addressed) and memory ops carry a 16-bit
  big-endian address. sel7 also tested with the mailbox command
  nibbles: still no ack, no geometry.
- **ISA model v2** (2026-12-23, `tools/dsp_isa.py`): corpus statistics
  support a mixed field layout, not one uniform format:
  - Memory-op family: `{op8, addr16 BE}` - e.g. `D0 3FB1`, `D0 3F15`
    (DPRAM), `90 D707`, `D1 C517`. Operands span a 64K word space with
    clear regions: 0x0000-0x3FFF DPRAM (0x3F06 = PCM_CTRL verified),
    0x4000-0x7FFF internal RAM, 0x8000-0xFFFF registers/peripherals
    (kernel touches 0xEE00-0xEF00 there).
  - ALU family: small register/immediate fields, e.g. op 0x14
    operands `5705 5715 7705 7523`, op 0x10 `4705 6705`.
  - Branch evidence: op 0x14 has repeated identical targets in program
    space (0x13A3 x5, 0x1A06 x7, 0x1A16 x4, 0x1E1F x4) = loops/calls.
  - Top-byte histogram has 222 distinct values - the top byte is only an
    opcode for the memory-op family; other families pack registers there.
  - DSP core is MediaTek-proprietary (Tech Brief: "single digital signal
    processor core"); no public ISA documentation exists.
- **PCM start protocol found in stock PcmSink** (2026-12-23, secmain
  Thumb): the AP accesses DSP_PCM_CTRL as `0x82207E00+0xC` (computed -
  hence 0 literal hits). Start (`0xF03038CE`): write CTRL=1 (INIT),
  poll until CTRL==8 (RUNNING), then set the ring read pointer at
  `0x82207E10`. Service (`0xF030363C`): if CTRL==2 (READY) the AP reads
  the W/R pointers (+0xE/+0x10), clears them and writes CTRL=4
  (START). Stop (`0xF030394E`): CTRL=0, wait for 0, force 0x40 (ABORT)
  if still 8. Boot init (`0xF026B940`) preloads the `0x82207E60+0xC`
  flags (|= 0x10/0x20/0x40).
- **Big DSP modules decoded** (2026-12-23, Unicorn resource decoder):
  stock selectors 0x1771/0x1772/0x1773 = 24990/25638/9825 B, all loaded
  at DSP address 0x460 bank 4 (descriptor word0 = DSP address; verified
  against selector 0x19 = 0xC00). sel 0x1771 references the PCM R-ptr
  mailbox (`243F07` word 7009). `auddsp 6001` support added.
- **HW result with 0x1771 loaded**: DSP boot handshake OK, but mailbox
  still all zero and CTRL stays 1 after the AP writes it (the DSP never
  transitions 1 -> 2 -> 8). So even the largest stock DSP image does
  not start the PCM service from the AP-visible state; the remaining
  gate is DSP-internal (or an IPC interrupt the AP must raise).
- **Geometry + CTRL together still ignored** (2026-12-23): ring preload
  `0x82207E6C/6E/70 = 1000/0400/0000` reads back correctly, then
  `PCM_CTRL=1` stays 1 (no 2, no 8) for seconds. The stock start
  sequence (CTRL=1, poll 8, set read ptr; READY->START; stop 0/0x40) is
  now ported as `audio_pcm_dsp_start/stop` (console `audstart`/`audstop`)
  and HW-verified: `AUDSTART ctl=1 TIMEOUT`, `AUDSTOP ctl=0 OK` - the AP
  side is stock-complete; the DSP still never leaves INIT.
- **Loaded-island execution is unproven** (2026-12-23): the ROM
  handshake (0x5555 / 0x8888) works with zero islands loaded and the
  DPRAM publish (`0x82207C50 = 2E80 2F20 2FC0 3100`) is identical after
  `auddsp 0/5/7/6001`. A DPRAM checksum diff was tried as the decisive
  test and is INCONCLUSIVE by construction: two identical `auddsp 0`
  boots give different sums (0x82202000: 8DD19 vs 8DF5F; 0x82207000:
  3007D vs 30039), so the region is nondeterministic per boot and
  checksums cannot distinguish loaded-image effects from noise.
  `dspprobe` (in-boot before/after hash diff) gives the same answer:
  `dspprobe 7` and the control `dspprobe 0` produce identical diffs
  (block 0x2000 = EF14 A37B 50C7 62F7..., block 0x7000 = 0006 0041
  0002 39D4, the same 0x7F00 rotations), so no loaded island has any
  observable DPRAM effect beyond boot noise. A different test is
  needed (e.g. a deliberately observable code patch, which requires
  ISA knowledge).
- **DSP core identified as ADSP-21xx-compatible** (2026-12-23, major):
  the MTK DSP is Analog Devices ADSP-2100-family compatible (precedent:
  osmocom's MT6235 research says MTK DSPs are ADSP-218x). Evidence
  matched against the public ADSP-2100 Family User's Manual opcode tables
  and MAME's adsp2100 core:
  - 24-bit instructions, 14-bit address spaces - exactly matches the
    16K-word (32 KB) DPRAM window.
  - Type 3 (DM read/write immediate): top bits 100, D=bit20 (0 read,
    1 write), RGP=bits[19:18], ADDR=bits[17:4], REG=bits[3:0]. Our sel7
    Type-3 address fields cluster in real memory regions (0x1000-0x1FFF,
    0x3000-0x3FFF, 0x7000) instead of spreading uniformly.
  - Jump/call family (top byte 0x18-0x1F, ADDR=bits[17:4], COND=bits[3:0]):
    110 candidates in sel7, 74 targeting the firmware's own loaded range,
    with repeated targets (0x1961 many times) and same target with
    different condition codes (`19961C`/`199614`) = compiled control flow.
  - NOP = 0x000000 (matches ADSP) - 21 in sel7 including the 18-word pad
    after the entry vectors.
- **ADSP disassembly progress** (2026-12-23): `tools/adsp_dasm.py` now
  implements the documented families faithfully (MAME 2100dasm field
  extraction). Findings: sel5 has 22 MODE CONTROL instructions; sel7
  sets `IMASK = $2DC8` then `$3DC8` at words 6073/6078 (real interrupt
  setup) and contains `DO $0518 UNTIL 3`, `IF FLAG_IN JUMP $34B0`;
  the kernel prologue decodes as repeated DM/PM reads via fixed DAG
  registers. No island sets any DAG pointer into the mailbox
  (`0x3E00-0x3F40`): I-register loads cluster at 0x15xx-0x1Dxx only, so
  the PCM mailbox service is likely DSP-ROM code, gated by a condition
  the AP cannot see. DSP PM is write-only from the AP (`0x8200xxxx`
  reads 0), so ROM code cannot be read back for offline analysis.
- **TDMA-only gate tested** (2026-12-23): enabled the documented clock
  (`wr 83000018 4 1`), frame wrap (`83020004=4999`), event threshold
  (`8302000C=4939`), and event 0 (`83020150=2`). The live counter at
  `0x83020000` advanced (`0x293`) and was readable. Running
  `audsine 440 500` with this frame active still reports `start=1,
  geom=0`, `0x82207B14=0x8000`; TDMA being off is not the sole startup
  blocker. Earlier cold-boot reads of the TDMA counter stalled before
  this clock/frame setup; the later setup resolves that access hang.
  Post-probe snapshot: PCM control `0x82207E0C=1`, read/write pointers
  `0x82207E0E/10=0`, and DSP-to-MCU pending status `0x82CA0010=0`.
  Audio init's DSP frame-sync writes also read back (`0x83020184=0x26F`,
  `0x830204F0=0x36`). This points beyond basic TDMA clock/frame enable:
  there is still no DSP PCM task transition or completion interrupt.
- **DSP PM is write-only from the AP** (re-verified 2026-12-23:
  `0x82041180` and `0x82040000` read 0 after loading sel7) - DSP ROM and
  loaded code cannot be read back for offline analysis.
- **Function map pass** (2026-12-23): in-range call targets are sparse
  (sel7: 5 calls / 25 jumps; sel5: 4/9; 0x1771: 2/9) - most transfers are
  jumps or indirect, consistent with an overlay-style firmware. sel7 and
  0x1771 share call targets 0x0564 (x2) and 0x1475, i.e. they are builds
  of the same code base. Artifact: re2-artifacts/dsp/sel7_functions.csv.
- **Next step:** recover the DSP code map from sel7's IMASK/jump sites
  and the DSP's SPORT/control register setup; look for the ROM->patch
  entry convention (where PM 0x400/0x460 are called from); TDMA bring-up
  (Phase 4) as the candidate unlock for DSP task scheduling.
- **Stock audio DM initialization now replayed and HW-verified**
  (2026-12-23): recovered secmain copies from `0xF026B8DA` and its callees:
  82 words from `secmain+0x1007ABB8` to `0x82130190`, 40 words from
  `secmain+0x100678B8` to `0x82130234`, and 32 words from
  `secmain+0x10067908` to `0x82130284`. Added these exact constants in
  `firmware/hal/dsp_audio_init_data.h`; device reads match (`0060`,
  `E342`, `EDBA` at the respective first words). Also replayed the stock
  preamble writes `0x82207CAA=0x000E` and `0x82207CAE=0x0405`; both read
  back correctly. `audsine 440 500` still reports `start=1 geom=0` and
  the DSP remains INIT (`0x82207B14=0x8000`). This closes the missing
  static DM init hypothesis, but confirms the remaining gate is DSP task
  execution/startup (TDMA/ROM dispatch or another boot-time service).

## P15 — Firmware self-update over USB (session 2026-12-22) — WORKING

- The phone now rewrites its own NOR slot (`0x00A000..0x1FC000`) from an
  image uploaded over the USB console: `fwraw <off> <len> <fnv> <total>`
  captures raw CDC payload into a PSRAM staging buffer (endpoint handler
  copies directly - the 128-byte line ring is bypassed), FNV-checks each
  chunk and acks; `fwapply <len> <fnv>` validates the staged GFH image
  (magic, sig type, load address, jump offset, file_len), backs up the
  running image to PSRAM, erases/programs/verifies the slot from PSRAM
  with IRQ+FIQ masked and resets (`WDT_SWRST`, armed-WDT fallback).
  Host side: `python3 lava_dbg.py --yes fwup firmware/build/fw_flash_gfh.bin`.
- **Root cause of the live-slot hang** (two bricks before it was found):
  the SFI driver's own irq helpers live in the sector being erased -
  `hal_irq_save` ARM body at `0x1000A7A4`, `hal_irq_restore` at
  `0x1000A7B4`, both inside sector `0xA000`, and the exception vectors
  are at the image entry `0xA5B0`. After the first sector erase, the
  post-erase `hal_irq_restore` fetched erased code → undefined
  instruction → vector fetch from erased flash → lockup. Spare-region
  runs (`fwsafe`) never hit it, which is why they always passed.
- Fix: `nor_irq_external(1)` - while the self-update owns interrupt
  state, the SFI driver skips its own save/restore. FIQ is masked too
  (`hal_irq_fiq_save`, start.S) since FIQ targets may live in the slot.
- Verified on device: full apply of a 463 KB image, automatic reset,
  reboot into the new build, NOR readback byte-identical to the
  uploaded file; every later build in this session deployed through
  the same path in seconds.
- Related observation: the AP's DPRAM window aliases every 32 KB
  (`0x8220X000` ≡ `0x8228X000`), which is why a full-bank hash scan
  shows mirrored blocks.
- Recovery if an update ever fails: `lava_flasher.py` `[5]` (flash
  `fw_flash_gfh.bin`) or `[7]` (full stock restore) over BROM.

## P16 — Freeze auto-reboot (session 2026-12-22) — WORKING

- Tick-ISR detector (`xTaskIncrementTick`): when no task's loop mark has
  moved for 20 s, write `WDT_SWRST = 0x1209` → hardware reset. Catches
  cooperative-scheduler freezes (a spinning/deadlocked task starves all
  tasks but not interrupts).
- **HW verified** (`hangtest`, which deliberately wedges the USB task):
  uptime 53 s before → host loses the device → reconnects at wall
  +36 s with uptime 16 s. The phone recovers itself; no battery pull.
- Not covered: hangs with IRQs disabled (ISR cannot run) - the
  self-update path kicks the HW WDT inside its own loops instead.
- HW WDT measurement (`wdt arm`) is parked: `code=255` reset after
  ~1 min, `code=32` froze the phone instead, state survives warm reset.
  Recovery on this phone = remove the battery (holding power does not
  reset it).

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
