.section .text.boot
.syntax unified
.arch armv5te
.arm

.global _start
.extern _data_load
.extern _data_start
.extern _data_end
.extern _bss_start
.extern _bss_end
.extern _noinit_start
.extern _noinit_end
.extern crash_rec
.extern _stack_top
.extern _stack_irq_top
.extern _stack_abt_top
.extern _stack_und_top
.extern main

_start:
    /* Exception vectors (matching MAUI layout at 0x1000a5b0).
     * All faults share one entry that captures PC/LR/SPSR to .noinit,
     * then WDT software-reset so the next boot can report the crash. */
    b       reset_handler                 /* 0x00 reset */
    b       fault_entry                   /* 0x04 undefined instruction */
    b       fault_entry                   /* 0x08 software interrupt */
    b       fault_entry                   /* 0x0c prefetch abort */
    b       fault_entry                   /* 0x10 data abort */
    b       fault_entry                   /* 0x14 reserved */
    b       fault_entry                   /* 0x1c IRQ */
    b       fault_entry                   /* 0x20 FIQ */

reset_handler:
    /* Set up exception stacks (UND, ABT, IRQ, FIQ) before entering SVC
     * so fault_entry never dereferences an uninitialized banked r13. */
    mrs     r0, cpsr
    bic     r0, r0, #0x1f
    orr     r1, r0, #0xdb                   /* UND */
    msr     cpsr_fsxc, r1
    ldr     r13, =_stack_und_top
    orr     r1, r0, #0xd7                   /* ABT */
    msr     cpsr_fsxc, r1
    ldr     r13, =_stack_abt_top
    orr     r1, r0, #0xd2                   /* IRQ */
    msr     cpsr_fsxc, r1
    ldr     r13, =_stack_irq_top
    orr     r1, r0, #0xd1                   /* FIQ (shares UND slot) */
    msr     cpsr_fsxc, r1
    ldr     r13, =_stack_und_top
    orr     r1, r0, #0xd3                   /* SVC with IRQ/FIQ disabled */
    msr     cpsr_fsxc, r1

    /* Disable MT6261 Watchdog: 32-bit read-modify-write of
     * (mode | 0x2200) & ~1, exactly like the BootROM at 0x5730. */
    ldr     r0, =0xA0030000
    ldr     r1, [r0]
    orr     r1, r1, #0x2200
    bic     r1, r1, #1
    str     r1, [r0]

    /* Disable and invalidate MT6261 AHB cache/MPU (0xA0530000) if left active
     * by BL1, keeping SRAM DMA buffers coherent on cold flash boot. */
    ldr     r0, =0xA0530000
    ldrh    r1, [r0]
    bic     r1, r1, #3
    strh    r1, [r0]
    mov     r1, #3
    str     r1, [r0, #4]

    /* SVC stack: disjoint region below the UND/ABT/IRQ carves
     * (audit P1-3: previously SVC grew down INTO the carves). */
    ldr     r13, =_stack_und_top

    /* Copy .data from load address to SRAM if needed */
    ldr     r0, =_data_load
    ldr     r1, =_data_start
    ldr     r2, =_data_end
    cmp     r0, r1
    beq     zero_bss
data_loop:
    cmp     r1, r2
    ldrlo   r3, [r0], #4
    strlo   r3, [r1], #4
    blo     data_loop

zero_bss:
    /* Zero .bss */
    ldr     r0, =_bss_start
    ldr     r1, =_bss_end
    mov     r2, #0
bss_loop:
    cmp     r0, r1
    strlo   r2, [r0], #4
    blo     bss_loop

    /* Clear .noinit only on cold POR.  Read RTC_BBPU[bit2]: BL1's power-latch
     * sets it when waking from battery hold; cold POR clears it, so preserve
     * the retained crash record / stack watermark across warm resets only. */
    ldr     r0, =0xA0710000
    ldrh    r1, [r0]
    tst     r1, #0x0004
    bne     keep_noinit
    ldr     r0, =_noinit_start
    ldr     r1, =_noinit_end
    mov     r2, #0
noinit_loop:
    cmp     r0, r1
    strlo   r2, [r0], #4
    blo     noinit_loop
keep_noinit:

    /* Call C entry */
    bl      main

hang:
    /* ARM7EJ-S is ARMv5TE: no WFI/WFE.  Spin with the watchdog disabled. */
    b       hang

/* fault_entry: shared by all fault vectors (0x04..0x20).
 * On entry: lr = return address, spsr = saved CPSR.
 * Build a 3-word frame [spsr, lr, pc] on stack, call fault_save. */
    .global fault_entry
fault_entry:
    /* lr is return address = faulting PC.  spsr is faulting CPSR. */
    mrs     r0, spsr
    sub     r13, r13, #12                 /* 3 words */
    str     r0, [r13, #0]                 /* spsr */
    str     lr, [r13, #4]                 /* lr = fault PC */
    /* pc = vector address; lr on exception entry = faulting PC for most
     * exception types.  Use lr as pc. */
    mov     r0, r13                       /* fault_save(r0 = frame pointer) */
    b       fault_save

/* fault_save(r0 = frame pointer): record [spsr, lr, pc] to crash_rec in
 * .noinit SRAM, then WDT software-reset so the next boot can report it.
 * Frame layout: spsr@0, lr@4, pc@8 (pc == lr for our capture). */
fault_save:
    ldr     r1, =crash_rec
    ldr     r2, =0xD341BAD1
    str     r2, [r1]                      /* magic */
    ldr     r2, [r0, #0]
    str     r2, [r1, #4]                  /* spsr */
    ldr     r2, [r0, #4]
    str     r2, [r1, #8]                  /* lr = fault PC */
    str     r2, [r1, #12]                 /* pc (same as lr) */
    mov     r2, r13
    str     r2, [r1, #16]                 /* sp at fault entry */
    /* Enable WDT (LENGTH + MODE key) then software-reset, so the
     * reset actually fires even though boot disabled the WDT;
     * next boot's USB `i` diag shows previous-boot CLR/CPC (audit B2). */
    ldr     r1, =0xA0030004
    ldr     r2, =0x1FE8
    str     r2, [r1]                    /* LENGTH = (255<<5)|8 */
    ldr     r1, =0xA0030000
    ldr     r2, [r1]
    orr     r2, r2, #0x2200
    orr     r2, r2, #1
    str     r2, [r1]                    /* MODE key 0x22 + enable */
    /* WDT software reset (BootROM/fernly key at 0xA003001C). */
    ldr     r2, =0x1209
    ldr     r1, =0xA003001C
    str     r2, [r1]
    b       .                             /* WDT should reset; spin if not */

fault:
    /* Direct WDT software reset (fallback if fault_save fails). */
    ldr     r0, =0xA003001C
    ldr     r1, =0x1209
    str     r1, [r0]
    b       fault