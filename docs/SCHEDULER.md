# Scheduler — SHIPPING (freeze fixed, HW-verified 2026-12-08)

Status: **HW-verified 2026-12-08**. A/B flash test passed: heartbeat
tick climbed past the old freeze point (TICK 383→442+ over minutes,
old signature was HB=1 / XTK≈357), all four tasks running (RUN=15),
SD mount + keypad navigation exercised under scheduler, crash
record clean (CLR/CPC=0). `ENABLE_SCHEDULER` is now in the default
Makefile flash build; `make build/fw_superloop_gfh.bin` keeps the
pre-scheduler fallback. UI tick ownership (cleanup stage 2): the UI
task is the single LCD writer (50 ms decimated tick); the BAT task
no longer calls `ui_app_tick()` - it only samples battery/charger.
Root cause below (freeze-reanalysis
subagent: disassembly byte-for-byte + Unicorn emulation).

## RESOLVED: SWI frame rotation (the ~10 s freeze)

The SWI save pushed SPSR *below* the register frame
(`stmfd sp!,{r12}` after `stmfd sp!,{r0-r12,lr}`), while restore and
the INIT frame expect SPSR *above* `lr`. Every resume of a
previously-yielded task was therefore rotated by one slot:
`pc = old r12`, `SPSR = old lr`. Death occurred deterministically at
the **first resume-after-yield** (all-delayed spin → USB wake),
explaining HB=1, SPIN=0 at last paint, XTK≈357, canaries never
tripping (checks run before the fatal restore), and
freeze-vs-boot-loop variance (garbage Thumb sometimes faults into
`fault_entry` → WDT loop, sometimes lands in a silent loop).

Fix (both halves required): save `str r12,[sp,#56]`; restore
`ldr r12,[sp]` (no post-increment). Disasm-verified in the rebuilt
`fw_ram_sched.elf`. Also applied: `SCHED_STACK_USB 96→192` words
(USB task chain overflows ~308 B usable on `cam9`/`sd`/`i` commands —
rank #2 secondary bug).

**Regression check:** flash the default build; USB console `i` must
show TICK climbing with RUN=15 and previous-boot CPC=0 (the `SCH=`
field is hardcoded 0 — use RUN/TICK). Per-task counters
(`g_run_*`/`g_switches`) exist in code but are not displayed.

## How to build

Default flash build = scheduler ON (`make build/fw_flash_gfh.bin`,
`-DENABLE_SCHEDULER` in `Makefile`). Pre-scheduler fallback:
`make build/fw_superloop_gfh.bin`. Verify after linking:
`arm-none-eabi-objdump -h firmware/build/fw_flash.elf | grep '\.text'`
must show `1000a5b0`. (The former manual gcc recipe is obsolete —
the Makefile targets above are the build.)

RAM-sched target (`make build/fw_ram_sched.bin`, HB+USB only) also
exists but is **not** the preferred test path: in the simple_da
download context, PSRAM bank-0 vector installs need EMI init that
nobody performs there (see below). Flash-context testing works
because BL1 initialized EMI.

## What works (all HW-verified)

- `irq_init()` completes in flash context: vectors copy to PSRAM
  (`wrote0 v=E59FF018` readback ✓), CIRQ init, GPT1 tick started.
- All 4 tasks created (HB/BAT/UI/USB), scheduler starts, context
  switches via SWI work, heartbeat blinks; BAT samples battery/
  charger only and never draws (stage 2); USB `i` diag shows
  CSTG=9/RUN=15 when running; tick ISR ~200 Hz.
- USB enumeration completes (ttyACM0) with the timed wait in
  `boot_usb_log`.
- Tick accounting proven: `tickspin=0` over 91k+ ticks (GPT1 ISR sole
  source; the masked-spin double-count is gone).
- Stacks measured via `tasks` watermarks (2026-12-08): HB 56w (peak
  36w), BAT 64w (peak 40w), UI 224w (peak 131w), USB 256w (peak
  172w under v2 console load). Two historical overflows found by
  bisect + canary strobe: UI 256w in stage-2 era (tick chain), USB
  144w under v2 dispatch — both fixed by the sizes above.
- Task entry via Thumb trampoline (entry in r11; SWI restore owns
  r12 for SPSR). A task returning lands in `vTaskExitStub` (counted
  spin), never restarts silently.

## Historical: freeze signature (RESOLVED — see top of file)

Signature (multiple builds): scheduler runs correctly for seconds,
then **everything stops** (LED static, LCD frozen at last battery
redraw, USB console dead). Tick counter at freeze (LCD `XTK:`)
≈ 357–360 in two different builds; `TICK:` (HB iterations) = 1;
`SPIN:` (all-delayed spin iterations) = 0 in the measured run;
GPT IRQ dispatch count ≈ XTK. With WDT-on-fault enabled, some
builds boot-loop instead of freezing (fault → reset → repeat).

Root cause: SWI frame rotation (top of file). The rest of this
section is the pre-fix record. Ruled out by instrumented builds:
- Stack overflow (canaries in `vTaskSwitchContext` never tripped;
  measured depths fit with >3× margin — see kernel hunt report).
- List-integrity trip never fired (slow-blink pattern never seen).
- Tick source death alone (XTK/IRQ counters prove tick flows;
  freeze happens with tick healthy at ~360).

Historical suspects (all superseded by the SWI-frame root cause;
`CPC` is now read via USB `i` previous-boot fields). Latent hazards
noted during the hunt, still worth knowing:
1. **SWI handler pre-mask window** (stmfd → IRQ mask): traced safe
   today (tick ISR never switches), but any future state touched
   before the mask becomes a hazard. Mask-first needs a scratch
   reg save-order redesign.
2. **Global critical-section nesting** (`ulCriticalNesting` +
   `ulSavedInterruptMask` are globals, not per-task): safe only
   because nothing yields inside a critical section today.

## Bugs found & fixed along the way (do not regress)

1. **GCC null-deref UB**: vector stores through `(uint32_t*)0` were
   deleted by the compiler. Fix: `volatile` + opaque-address asm
   barrier (`hal/irq.c`, `kernel/port/port.c`).
2. **`.text` misalignment**: `vector_table __attribute__((aligned(32)))`
   bumped `.text` start 0x1000A5B0→0x1000A5C0, shifting every literal
   pool vs the GFH entry point. Attribute removed — **any** new
   aligned(32) data in flash builds must be checked against
   `objdump -h` (`.text` must stay at `0x1000A5B0`).
3. **`os_log` asm critical section** (`.arm`-switch inline asm in a
   Thumb TU) wedged boot at first call. Same pattern replaced in
   port by naked helpers in `kernel/port/port_arm.S` (ARM TU).
   **Rule: never put `.arm`-switch inline asm in Thumb C functions;
   use naked functions in `port_arm.S` or `.S` files.**
4. **GPT1 prescaler**: POR default runs ~16× slow (79 ms tick).
   Full `GPT1_PS=0` write kills GPT4 (shared field). Fix: RMW
   clear only bits[3:0] (`GPT1_PS &= ~0xFu`).
5. **Tick during switch**: SWI handler now masks IRQ before
   `vTaskSwitchContext` (entry inherits I=0 — masking must be
   explicit). `vTaskDelay` list surgery under critical section.
6. **Per-task SPSR** saved/restored in SWI frame (15-word frames;
   initial frame carries SPSR slot 0x33). Without it, every resume
   inherited the yielder's CPSR.
7. **IRQ_SEL identity writes removed** (stock never writes them;
   possible bus hang in flash context).
8. **Enumeration window**: bisect marker delays created ~16 s of
   blind time killing USB enumeration. `boot_usb_log` now waits
   (≤800 ms, CHRDET-gated) for `usb_is_configured()`.

## Regression checklist (only if the freeze ever returns)

1. Flash default build; read previous-boot `CPC=` via USB `i`; map
   via `arm-none-eabi-nm firmware/build/fw_flash.elf`.
2. Rebuild with that PC's function as suspect #1; canary/list-
   integrity patterns already in `kernel/tasks.c`.
3. Check USB `i` (CSTG/RUN/PSTG/PRUN + previous-boot CPC). Per-task
   counters exist in code but are not displayed — re-add them to
   `usb_print_diag()` before relying on this step.
4. DONE: LCD diag counters removed, scheduler enabled by default
   (`Makefile`), morning queue re-run under scheduler (header).

## Kernel services completed (2026-12-08 eve)

- **Per-task watchdog (record-only)**: `xTaskIncrementTick` trips a
  task when its `TASK_LOOP_BEGIN` mark age exceeds budget*1.5
  (budgets set at create in `main.c`: HB 2500 ms, BAT 5000 ms, UI
  2000 ms, USB 15000 ms; HB/UI raised after HW showed cooperative
  paint latency false-tripping the tighter values). Latches per episode, cleared by next loop
  begin. Inspect: `wd` console command (total + last trip) and the
  per-task `wd=` field in `tasks`.
- **Freeze auto-reboot (2026-12-22, HW-verified)**: when *no* task has
  looped for 20 s (minimum loop-mark age across all tasks), the tick
  ISR writes `WDT_SWRST = 0x1209` and the phone reboots itself. A
  cooperative scheduler cannot run a recovery task while one task
  spins, but the tick ISR still runs, so the check lives there. Test:
  `hangtest` deliberately wedges the USB task - the phone resets ~20 s
  after the freeze and re-enumerates ~15 s later. IRQ-off hangs are
  not covered (the ISR cannot run); the self-update path kicks the HW
  WDT inside its own loops instead.
- **Binary semaphore + queue** (`tasks.c`, blocking with timeout;
  `semaphore.c`/`queue.c` are documentation TUs): waiters join the
  wait list via `xEventListItem` and the delayed list with their
  deadline; `sem_wake_one` wakes FIFO but skips already-timed-out
  waiters (tick moved them to ready - a late Give then sets the
  count instead of losing the token). `xQueueSendFromISR` /
  `xQueueReceiveFromISR` are zero-timeout, never yield (cooperative
  kernel: woken tasks run at the next yield). No delete APIs, no
  priority inheritance. Self-test: `ktest` console command
  (one-shot per boot; spawns a giver task that sleeps forever after).
- **Main (SVC) stack watermark**: boot fills the free SVC stack
  region with `0xA5A5A5A5` at `main()` entry (below current SP);
  `stack` console command reports base/top/lowest/retained-min
  (`.noinit` retains the min across warm boots).
- **HW watchdog measurement**: `wdt` (status), `wdt arm <code 1-255>
  <hold_ms>` (LENGTH=(code<<5)|8, MODE key 0x2200+enable; USB loop
  kicks until the hold deadline, then stops and the part resets -
  period is measured from host wall-clock), `wdt dis`. Disarmed by
  default. Measured 2026-12-22 on HW: `code=255` reset the part after
  roughly a minute, but `code=32` froze the phone instead of resetting
  it, and the WDT state survives the warm reset - recovery on this
  phone is removing the battery (holding power does not reset it).
  The HW WDT is therefore not used for the auto-reboot above.
- **WDT register semantics** (DZ09/MT6261 SDK `hal_rgu.h`, 2026-12-23):
  `MODE` bits: 0 ENABLE, 1 EXTPOL, 2 EXTEN, 3 WDIRQ, 4 **WDAUTOR**
  (auto-reset; without it an expiry raises an IRQ instead of resetting -
  the likely cause of the `wdt arm` freezes), key `0x2200` in [15:8].
  `LENGTH` = `((sec*32768/512)&0x7FF)<<5 | 0x0008`. `RESTART` key
  `0x1971`, `SWRST` key `0x1209`. `STA` (+0x0C): bit15 HW reset cause,
  bit14 SW reset cause.
- **Task-return stub**: `vTaskExitStub` now delays 5 s per pass
  instead of bare-spinning (a bare spin starves a cooperative
  scheduler).
- **`ktest` HW-verified** (all 17 steps): semaphore timeout/transfer,
  queue send/recv/full/empty, cross-task blocked wake at exactly
  dt=30 ticks. USB stack peak with ktest loaded: 143w of 256w.
- **SWI frame SPSR clobber (root-caused via ktest, 2026-12-08)**:
  the SWI save epilogue stored SPSR at `[sp,#56]` after `stmfd`,
  i.e. into the caller's lowest stack local at old SP. Every yield
  from LTO-inlined code overwrote that local with CPSR (observed:
  semaphore pointer became `0x60000033`). Boot tasks survived
  because their yields sit at function tails with dead bottom
  locals. Fix: push SPSR *first* (`str r12,[sp,#-4]!` then
  `stmfd`), giving a true 15-word frame below old SP, and
  post-increment past the SPSR slot on restore. **Regression rule:
  any new yield-then-use-local pattern must be retested - this bug
  class is silent.** The earlier "UI/USB stack overflow" freezes
  during ktest development were this bug, not stack size.
- **HW WDT period measured**: LENGTH code 255 ≈ 2.4-3.0 s,
  64 ≈ 0.6 s, 16 ≈ 0.15 s (≈9-12 ms per code step; the stock
  doc's "255 ≈ 4 s" estimate was wrong). `wdt dis` after reset
  reads MODE=0 (enable+EXTEN cleared by our disarm write; POR
  default MODE=0x4, LENGTH=0xFFE0). WDT reset clears LENGTH/MODE
  enable - no reset loop after expiry. Still disarmed by default.
5. RAM-boot path (optional, still open): EMI init for simple_da
   context — see `docs/reports/RE2_CONSOLIDATION.md`. CPC data no longer needed.
