# Overnight run log (2026-12-08 autonomous session)

> **SUPERSEDED later 2026-12-08:** scheduler shipped default-ON
> (`28e03e7`), stage-2 tick ownership, UI cleanup stages 1–4, app
> pages deleted (`0b0136c`). Below is the morning snapshot; treat
> status lines as historical.

Everything below is committed locally (not pushed unless noted).
Default flash build + RAM-sched builds verified after every chunk.

## Landed

- **Scheduler UB fix**: vector-table stores through (void*)0 were
  deleted by GCC (proven: `STR r6,[r6]`+UDF in shipped binary, no
  `wrote0`). Fixed with volatile + opaque-address asm barrier in
  `hal/irq.c` and `kernel/port/port.c`. Removed blind
  `0xA00500E0=0x001F0000` write (BROM delay-calibration field, not
  an enable). Sched target links `boot/ram.ld` (0x70008800) per
  `Makefile`; `ram_sched.ld` is unused.
- **Kernel heap**: first-fit free-list allocator replaces leaking
  bump allocator (double-free guarded; no coalescing).
- **HW I²C driver** (`hal/i2c.c`): stock transfer `0x1004903C`
  sequence, clear→set poll. Unreferenced → stripped until used.
- **BTIF transport** (`hal/btif.c`): polled PIO + HCI framing +
  clock gates + HCI script sender (table `0x10066F40`) + `0xFCC4`
  patch download from XIP flash `0x1007C9E6`. Script params are
  NVRAM record 0x4F (not in ROM) — bring-up blocked on params.
- **FM driver** (`hal/fm.c`): FSPI transport + stock 31-entry init
  table @ `0x1008467A`. CTRL entries 14/15 treated as delays (U).
- **Headset detect** (`hal/headset.c`): GPIO52/DIN1 b20, polled in
  superloop (`HS=` logs).
- **SD DMA read** (`hal/sd.c`): CMD17 template `0x891`, BLKLEN in
  SDC_CFG (old `blklen<<16` in SDC_CMD removed — prime hang
  suspect), GDMA chan 2 armed before CMD, DATSTA/GDMA-done waits.
  PIO fallback for unaligned buffers.
- **Audit batch**: per-mode stacks NOT done (see below); backlight
  clock order fixed; static SD sector buffers; GPT level IRQ;
  AFE base corrected to `0x82CD0000`; FM timeout propagation;
  keypad de-nested (poll every iteration) + END key via
  `[0xA0730048]` b0 (polarity assumed active-high, U); LCD DMA
  probe wired at panel init; superloop battery EMA; WDT kick
  implemented correctly but **still disabled** (period unverified);
  `os_log` critical section.
- **GSM LAPDm located** in sec-main (formatter `0xF030C86C`, UI
  sender `0xF02772D0`, SABM/DISC `0xF02CA7D0`, dispatch table
  `0xF0388150`) — see STOCK_RE correction. Implemented
  `services/lapdm.c` core with L1 callback seam. RX parser/T200
  delivery in stock still U; L1/DSP is the air-interface blocker.
- **Scheduler safety** (audit P0): per-mode stacks carved in all
  linker scripts (SVC top −512 IRQ / −128 ABT / −128 UND; FIQ
  shares UND); FIQ/UND/prefetch thunk double-LR-subtract removed;
  GPT1 ISR is now the primary tick source with a double-count-
  guarded GPT4 poll fallback in the switch-context spin.
- **Torch** on GPIO1 (console `t` toggle) + AUX telemetry field on the
  homescreen. END-key polarity + torch polarity assumed, verify
  in morning queue (steps 4–5).

## Boot-wedge postmortem (2026-12-08, HW-confirmed)

The first overnight flash build wedged at boot (LCD off, KPLED
static, no USB). Bisected over 4 flash cycles + host-side USB
checks: innocent — LCD DMA probe wiring, per-mode stacks,
backlight clock order, HS homescreen line (all restored).
**Culprit: the `os_log` asm critical section** (`.arm`↔`.thumb`
mode-switch inline asm in `services/log.c`): boot died at the
first `os_log()` call ("BOOT usb enumerated", pre-LCD). Exact
mechanism unproven (suspect literal-pool/interworking interaction
in the Thumb TU under LTO); the same idiom in
`portSET_INTERRUPT_MASK` (kernel critical sections) must be
treated as suspect until the sched HW test exercises it.
Reverted; `os_log` currently has no critical section (audit
P8.3 deferred to a proven-safe primitive).

## RAM-boot flapping lesson (2026-12-08)

RAM-jump "failures" (device stuck in BROM connect/disconnect
flap) were brown-out resets: **no battery inserted**. With the
battery in, the same image jumps and runs. Always test RAM
boots with the battery fitted; USB-only power is marginal
during PMU/USB init.

## Console flood lesson (2026-12-08)

Flooding the USB console with ~44 commands back-to-back desynced
the RX line parser (subsequent lines mis-parse → help text).
Slow down: one command, wait for its full response. Firmware-side
RX overrun handling is a TODO (audit P6-adjacent).

## Morning HW queue (exact order)

0. Flash current build (`python3 lava_flasher.py` → `5`), boot,
   sanity: KPLED blink + USB console `i`.
1. **EMI harvest** (flash boot, superloop console `p` peeks —
   read-only!): `pA0510000`, `pA0050000`, `pA0050008`,
   `pA0050010`, `pA0050018`, `pA0050020` … CON/GEN range,
   `pA00500C0`, `pA00500E0`, `pA0010320`, `pA0010324`,
   `pA0010328`. Record all — transplant table for the sched fix.
   **DONE 2026-12-08** (flash boot, 32-bit reads via console;
   host must use raw termios + `\r\n`, send a sacrificial first
   line after open): `EMI_REMAP(0xA0510000)=3`; EMI block
   `0xA0050000..0xA0050100` is **zero except** `+0x60=0x00001001`,
   `+0x70=0x00000011`, `+0x88=0x00000001`, `+0x90=0x100F0010`.
   (`+0xC0` IDLA / `+0xE0` IDLE read 0.) Transplant candidates are
   those four words; if the sched vector copy still hangs after
   the volatile fix, write them in `irq_init()` under
   `RAM_SCHED_TEST` and retest. Gate regs `0xA0010320/24/28`
   read back 0 (CLR registers are write-only; read CTL at
   `0x300/304/308` if gate state is needed).
2. **SD test**: insert microSD, console `sd`, record result +
   `log`. Success = mounted + file list. Failures: err −7 GDMA
   done timeout (try other `SD_GDMA_CHAN` values 1,3,14…),
   −8 DATSTA timeout, −9/−10 DATSTA errors. Note sector-0 sig.
   **DONE 2026-12-08: mounted via PIO** (30435 MB, 4 files).
   Fixes that mattered: SDC_CFG bit16 kept SET, CMD16 before
   CMD17, CMD word without blklen<<16. GDMA arming (chan 2)
   poisons CMD17 accept (CMDSTA bit1 timeout) — DMA path parked
   in `hal/sd.c` (`sd_read_sector_dma`, unused).
3. **Scheduler test**: `mtk_dump --wait 10 connect simple_da
   ./firmware/build/fw_ram_sched.bin 0x70008400` (NEW address).
   Expect `[IRQ] …` → `wrote0` → `vectors` → `gpt-started`, then
   heartbeat. Hang at wrote0 ⇒ EMI transplant from step 1.
4. **END key**: press END — watch for `KPD end dn/up` (polarity).
   **DONE: works, polarity active-high correct** (paired dn/up in
   os_log; key 5 also verified).
5. **Headset**: insert/remove — watch `HS=1/0` transitions.
   **DONE: `HS:` homescreen field goes 1 on insert** (0 on remove
   per earlier DIN1 probe). Live `HS=` serial prints also emitted
   on change.
6. **LCD DMA**: watch homescreen redraws (2 s) for corruption.
7. **Camera cam10**: not yet written (dispatch was pruned). Write
   it using `hal/i2c.c` + `+0x0C` status sampling, then flash-test.

## Known unknowns / not done

- Per-mode IRQ stacks: DONE this run (see Landed). Tick ISR is
  now primary (GPT4 poll fallback retained, guarded); GPT1
  delivery still unverified — watch tick advance in sched test.
- Vectors at 0x0 in default (non-scheduler) flash build come from
  BROM/EXT, not us — crash_rec may not fire (audit P1.1). Peek
  `p0` at 0x0 in both boots to see what's actually there.
- BT script params (NVRAM record 0x4F) — no ROM copy exists.
- FM CTRL entries 14/15 semantics; FM tuning/RDS unmapped.
- AFE register offsets at `0x82CD0000` unverified (base only).
- GSM L1/DSP: the hard blocker. LAPDm RX parser + T200 in stock
  still U. L23 (RR/MM/CC/SMS) not yet written beyond LAPDm.
- WDT period unverified (disabled by design).
- Probe commands (`cam9`, `scan`, `w`) still in flash build
  (audit P6.1 suggests HW_PROBE gating — deferred, sched/RAM
  builds depend on some of them for diagnostics).
