OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)

ENTRY(_start)

MEMORY
{
    /* MT6261 BROM SYSRAM ceiling is 0x7000B000 (verified in brom.bin 0x0034/0x81ec) */
    SRAM (rwx) : ORIGIN = 0x70008800, LENGTH = 0x00002800
}

SECTIONS
{
    .text : {
        KEEP(*(.text.boot))
        *(.text .text.*)
        *(.ramfunc .ramfunc.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > SRAM

    _data_load = LOADADDR(.data);
    .data : {
        _data_start = .;
        *(.data .data.*)
        . = ALIGN(4);
        _data_end = .;
    } > SRAM

    .bss : {
        _bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > SRAM

    /* Retained across warm resets: crash record + stack watermark live here.
     * Zeroed only at cold POR by start.S, not on every boot. */
    .noinit : {
        _noinit_start = .;
        *(.noinit .noinit.*)
        . = ALIGN(4);
        _noinit_end = .;
    } > SRAM

    _stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
    /* Per-mode stacks carved below _stack_top (ARM stacks grow downward).
     * FIQ reuses the UND slot; SVC sits strictly below UND. */
    _stack_irq_top = _stack_top;
    _stack_abt_top = _stack_irq_top - 256;
    _stack_und_top = _stack_abt_top - 128;
    _stack_svc_top = _stack_und_top - 128;

    /DISCARD/ : {
        *(.ARM.exidx* .ARM.extab*)
    }
}
ASSERT(_stack_svc_top >= _noinit_end && (_stack_svc_top - _noinit_end) >= 512, "Insufficient SVC stack budget (disjoint mode carves)");
