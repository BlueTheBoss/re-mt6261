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
    /* Exception vectors (matching MAUI layout at 0x1000a5b0) */
    b       reset_handler
    b       hang
    b       hang
    b       hang
    b       hang
    b       hang
    b       hang
    b       hang

reset_handler:
    /* Enter SVC mode with IRQ and FIQ disabled */
    mrs     r0, cpsr
    bic     r0, r0, #0x1f
    orr     r0, r0, #0xd3
    msr     cpsr_fsxc, r0

    /* Disable MT6261 Watchdog (0xA0030000 = 0x2200) */
    ldr     r0, =0xA0030000
    ldr     r1, =0x2200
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
    b       hang
