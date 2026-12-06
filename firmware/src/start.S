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
    .extern _stack_top
    .extern main

_start:
    /* Exception vectors (matching MAUI layout at 0x1000a5b0).
     * Any abort/undefined instruction triggers a watchdog software reset
     * instead of a silent infinite loop, so a fault is recoverable without
     * removing the battery. */
    b       reset_handler
    b       fault
    b       fault
    b       fault
    b       fault
    b       fault
    b       fault
    b       fault

reset_handler:
    /* Enter SVC mode with IRQ and FIQ disabled */
    mrs     r0, cpsr
    bic     r0, r0, #0x1f
    orr     r0, r0, #0xd3
    msr     cpsr_fsxc, r0

    /* Disable MT6261 Watchdog: 32-bit read-modify-write of
     * (mode | 0x2200) & ~1, exactly like the BootROM at 0x5730.
     * A 16-bit store leaves the upper half (and the enable bit) undefined. */
    ldr     r0, =0xA0030000
    ldr     r1, [r0]
    orr     r1, r1, #0x2200
    bic     r1, r1, #1
    str     r1, [r0]

    /* Invalidate and disable MT6261 AHB cache/MPU (0xA0530000) if left active
     * by BL1, keeping SRAM DMA buffers coherent on cold flash boot. */
    ldr     r0, =0xA0530000
    mov     r1, #3
    str     r1, [r0, #4]
    ldrh    r1, [r0]
    bic     r1, r1, #3
    strh    r1, [r0]

    /* Set up stack pointer in on-chip SRAM */
    ldr     sp, =_stack_top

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

    /* Call C entry */
    bl      main

hang:
    /* ARM7EJ-S is ARMv5TE: no WFI/WFE.  Spin with the watchdog disabled. */
    b       hang

fault:
    /* WDT software reset (same key and register the BootROM/fernly use). */
    ldr     r0, =0xA003001C
    ldr     r1, =0x1209
    str     r1, [r0]
    b       fault
