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

**A/B test:** flash the sched test image (recipe below), expect
`g_run_hb`/`g_sw_tick` ≫ 1 within 3 s, `g_switches` growing,
`crash_rec.magic` never set, >5 min soak. Falsifier: freeze at the
same point despite the patch. Cheaper pre-check: `CPC:` off a
boot-loop cycle should read a `.text` literal/veneer-region address
(USB's r12@svc) with garbage SPSR ≈ `0x1000Exxx`.

## How to build the scheduler test image

Default flash build = superloop (scheduler OFF, proven). Scheduler
test image is a manual build (not in the Makefile):

```bash
cd firmware
# FLASH_SRCS from the Makefile + -DENABLE_SCHEDULER (recipe updated
# 2026-12-08: nor/torch/ui sources are required now):
arm-none-eabi-gcc -march=armv5te -mthumb -mthumb-interwork -Os -flto \
  -Wall -Wextra -ffreestanding -nostdlib -fno-builtin -I. -Ikernel/include \
  -DFLASH_BUILD -DENABLE_SCHEDULER -T boot/flash.ld \
  boot/start.S hal/usb_serial.c hal/lcd.c hal/torch.c hal/nor.c main.c \
  services/fonts.c hal/headset.c hal/keypad.c hal/i2c.c hal/btif.c \
  hal/fm.c hal/sd.c hal/audio.c hal/irq.c services/log.c services/lapdm.c \
  services/gdisp.c services/ui_neobrutal.c services/ui_homescreen.c \
  services/ui_app.c kernel/port/port.c kernel/port/port_arm.S \
  kernel/port/mem.S kernel/tasks.c kernel/queue.c kernel/semaphore.c \
  -o /tmp/opencode/fw_flash_sched.elf -nostdlib -lgcc -flto \
  -Wl,--no-warn-rwx-segments
arm-none-eabi-objdump -h /tmp/opencode/fw_flash_sched.elf | grep '\.text'  # must be 1000a5b0
arm-none-eabi-objcopy -O binary /tmp/opencode/fw_flash_sched.elf /tmp/opencode/fw_flash_sched.bin
python3 boot/mk_gfh.py ../dump.bin /tmp/opencode/fw_flash_sched.bin /tmp/opencode/fw_flash_sched_gfh.bin
cp /tmp/opencode/fw_flash_sched_gfh.bin build/fw_flash_gfh.bin   # then flasher [5]
```

RAM-sched target (`make build/fw_ram_sched.bin`, HB+USB only) also
exists but is **not** the preferred test path: in the simple_da
download context, PSRAM bank-0 vector installs need EMI init that
nobody performs there (see below). Flash-context testing works
because BL1 initialized EMI.

## What works (all HW-verified)

- `irq_init()` completes in flash context: vectors copy to PSRAM
  (`wrote0 v=E59FF018` readback ✓), CIRQ init, GPT1 tick started.
- All 4 tasks created (HB/BAT/UI/USB), scheduler starts, context
  switches via SWI work, heartbeat blinks, battery task redraws
  (`CSTG=9, RUN=15` on LCD), tick ISR increments at ~200 Hz.
- USB enumeration completes (ttyACM0) with the timed wait in
  `boot_usb_log`.

## The remaining bug: freeze ~10 s after scheduler start (RESOLVED — see top of file)

Signature (multiple builds): scheduler runs correctly for seconds,
then **everything stops** (LED static, LCD frozen at last battery
redraw, USB console dead). Tick counter at freeze (LCD `XTK:`)
≈ 357–360 in two different builds; `TICK:` (HB iterations) = 1;
`SPIN:` (all-delayed spin iterations) = 0 in the measured run;
GPT IRQ dispatch count ≈ XTK. With WDT-on-fault enabled, some
builds boot-loop instead of freezing (fault → reset → repeat).

Not yet pinpointed. Ruled out by instrumented builds:
- Stack overflow (canaries in `vTaskSwitchContext` never tripped;
  measured depths fit with >3× margin — see kernel hunt report).
- List-integrity trip never fired (slow-blink pattern never seen).
- Tick source death alone (XTK/IRQ counters prove tick flows;
  freeze happens with tick healthy at ~360).

Prime suspects when resuming:
1. **Fault at a specific tick/switch** (~357): read `CPC:` (crash PC)
   from the homescreen during a boot-loop cycle — `fault_save`
   records it in `.noinit` and the homescreen shows previous-boot
   `CLR/CPC/CSP`. Map with `arm-none-eabi-nm` on the sched ELF.
   (User was asked; value not yet captured.)
2. **Workload-triggered corruption**: BAT redraws every 2 s
   (`ug_draw_homescreen` from BAT task), USB EP0 traffic after
   enumeration, UI keypad polls. Freeze correlates with seconds
   of *activity*, not a fixed instruction count alone.
3. **SWI handler pre-mask window** (stmfd → IRQ mask): traced safe
   today (tick ISR never switches), but any future state touched
   before the mask becomes a hazard. Mask-first needs a scratch
   reg save-order redesign.
4. **Global critical-section nesting** (`ulCriticalNesting` +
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

## Resume checklist

1. Flash sched image, let it boot-loop/freeze, read `CPC:` off the
   homescreen during a boot cycle; map via
   `arm-none-eabi-nm /tmp/opencode/fw_flash_sched.elf`.
2. Rebuild with that PC's function as suspect #1; add targeted
   canary/integrity checks around it (patterns exist in
   `tasks.c` —/stack canary + list integrity trips already in).
3. Check `HB/BAT/UI/USB/SW` LCD counters at freeze (they're in the
   homescreen diag now): the inflated counter names the wedged task.
4. Once stable >5 min: remove diag counters from LCD, enable
   scheduler in the default Makefile flash flags, re-run the full
   morning queue (SD/USB/keypad/headset) under scheduler.
5. RAM-boot path (optional): EMI init for simple_da context —
   harvest is in `docs/OVERNIGHT.md` (only +0x60/+0x70/+0x88/+0x90
   nonzero; wholesale clock ungate + transplant suspected of
   buss-stalling; GPT4 stayed alive in later tests — revisit with
   the `CPC:` data in hand).
