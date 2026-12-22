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
.extern _stack_svc_top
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
    b       fault_entry                   /* 0x18 IRQ */
    b       fault_entry                   /* 0x1c FIQ */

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

    /* SVC stack: disjoint region strictly below the IRQ/ABT/UND carves. */
    ldr     r13, =_stack_svc_top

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
 * On entry: lr = return address, spsr = saved CPSR, sp = fault-mode SP.
 * Reserve 8 bytes for spsr/lr first, then push r0-r12 (52B).
 * Frame: [r0..r12 @0..48][spsr @52][lr @56]; original sp = frame+60. */
    .global fault_entry
fault_entry:
    sub     sp, sp, #8
    stmfd   sp!, {r0-r12}
    mrs     r0, spsr
    str     r0, [sp, #52]                 /* spsr */
    str     lr, [sp, #56]                 /* lr */
    mov     r0, sp                        /* fault_save(frame) */
    b       fault_save

/* fault_save(r0 = frame): record crash_rec (.noinit), then WDT reset.
 * Layout (first 5 words keep legacy offsets for main.c compat):
 *   +0 magic +4 spsr +8 lr +12 pc(=lr) +16 sp(corrected entry sp)
 *   +20 type(0 undef/2 abt/3 irq/4 fiq/5 other) +24 cpsr
 *   +28 regs r0..r12 (13 words) +80 pxCurrentTCB +84 nesting +88 tick */
fault_save:
    ldr     r1, =crash_rec
    ldr     r2, =0xD341BAD1
    str     r2, [r1]                      /* magic */
    ldr     r2, [r0, #52]
    str     r2, [r1, #4]                  /* spsr */
    ldr     r2, [r0, #56]
    str     r2, [r1, #8]                  /* lr */
    str     r2, [r1, #12]                 /* pc (= lr) */
    add     r2, r0, #60
    str     r2, [r1, #16]                 /* sp = original entry sp */
#if defined(DUMP_BUILD)
    mov     r2, #20                       /* dump_main has 92B padded crash_rec */
    mov     r3, #0
ram_min:
    str     r3, [r1, r2]
    add     r2, r2, #4
    cmp     r2, #92
    bne     ram_min
    b       9f
#elif !defined(FLASH_BUILD) || defined(RAM_SCHED_TEST)
    b       9f                            /* 20B minimal crash_rec */
#endif
    mrs     r3, cpsr
    str     r3, [r1, #24]                 /* cpsr at fault */
    and     r2, r3, #0x1F                 /* current fault mode bits */
    mov     r3, #5                        /* type: other */
    cmp     r2, #0x1B
    moveq   r3, #0                        /* undef */
    cmp     r2, #0x17
    moveq   r3, #2                        /* abort */
    cmp     r2, #0x12
    moveq   r3, #3                        /* irq */
    cmp     r2, #0x11
    moveq   r3, #4                        /* fiq */
    str     r3, [r1, #20]                 /* type */
    mov     r2, #0
    add     r4, r1, #28                   /* regs[] destination */
1:  ldr     r3, [r0, r2]
    str     r3, [r4, r2]
    add     r2, r2, #4
    cmp     r2, #52
    bne     1b
#if defined(FLASH_BUILD) && defined(ENABLE_SCHEDULER)
    ldr     r2, =pxCurrentTCB
    ldr     r2, [r2]
    str     r2, [r1, #80]                 /* pxCurrentTCB */
    ldr     r2, =ulCriticalNesting
    ldr     r2, [r2]
    str     r2, [r1, #84]                 /* nesting */
    ldr     r2, =xTickCount
    ldr     r2, [r2]
    str     r2, [r1, #88]                 /* tick */
#else
    mov     r2, #0                        /* no kernel in superloop/RAM build */
    str     r2, [r1, #80]
    str     r2, [r1, #84]
    str     r2, [r1, #88]
#endif
9:  /* Enable WDT (LENGTH + MODE key) then software-reset, so the
     * reset actually fires even though boot disabled the WDT;
     * next boot's USB `i`/`crash` shows previous-boot CLR/CPC. */
    ldr     r1, =0xA0030004
    ldr     r2, =0x1FE8
    str     r2, [r1]                      /* LENGTH = (255<<5)|8 */
    ldr     r1, =0xA0030000
    ldr     r2, [r1]
    orr     r2, r2, #0x2200
    orr     r2, r2, #1
    str     r2, [r1]                      /* MODE key 0x22 + enable */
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

/* ARM-mode IRQ save/restore helpers available to all builds (including
 * RAM/dump builds that do not link kernel/port/port_arm.S).
 * hal_irq_restore restores ONLY bit7 (I=0x80), preserving mode/F/T. */
    .global hal_irq_save
    .type   hal_irq_save, %function
hal_irq_save:
    mrs     r0, cpsr
    orr     r1, r0, #0x80
    msr     cpsr_c, r1
    bx      lr

    .global hal_irq_restore
    .type   hal_irq_restore, %function
hal_irq_restore:
    mrs     r1, cpsr
    bic     r1, r1, #0x80
    and     r0, r0, #0x80
    orr     r1, r1, r0
    msr     cpsr_c, r1
    bx      lr

/* Mask IRQ and FIQ together; used by the self-update path, which may
 * rewrite the sectors holding FIQ vector targets. */
    .global hal_irq_fiq_save
    .type   hal_irq_fiq_save, %function
hal_irq_fiq_save:
    mrs     r0, cpsr
    orr     r1, r0, #0xC0
    msr     cpsr_c, r1
    bx      lr

/* Restore only bit6 (F) from the value hal_irq_fiq_save returned. */
    .global hal_fiq_restore
    .type   hal_fiq_restore, %function
hal_fiq_restore:
    mrs     r1, cpsr
    bic     r1, r1, #0x40
    and     r0, r0, #0x40
    orr     r1, r1, r0
    msr     cpsr_c, r1
    bx      lr