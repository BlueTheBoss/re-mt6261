OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)

ENTRY(_start)

MEMORY
{
    FLASH (rx) : ORIGIN = 0x1000A5B0, LENGTH = 0x0020AA50   /* ends 0x2B0000: settings pool reserved above */
    /* MT6261 BROM SYSRAM ceiling is 0x7000B000 */
    SRAM  (rwx) : ORIGIN = 0x70008000, LENGTH = 0x00003000
}

SECTIONS
{
    .text : {
        KEEP(*(.text.boot))
        *(.text .text.*)
        *(.rodata .rodata.*)
        . = ALIGN(4);
    } > FLASH

    _data_load = LOADADDR(.data);
    .data : {
        _data_start = .;
        *(.ramfunc .ramfunc.*)
        *(.data .data.*)
        . = ALIGN(4);
        _data_end = .;
    } > SRAM AT > FLASH

    .bss : {
        _bss_start = .;
        *(.bss .bss.*)
        *(COMMON)
        . = ALIGN(4);
        _bss_end = .;
    } > SRAM

    /* Retained across warm resets: crash record + stack watermark live here.
     * Not cleared by start.S (only cold POR clears it), so a post-reset boot
     * can report what crashed. */
    .noinit : {
        _noinit_start = .;
        *(.noinit .noinit.*)
        . = ALIGN(4);
        _noinit_end = .;
    } > SRAM

    _stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
    /* Per-mode stacks carved below the SVC stack top (audit P0.1:
     * all modes previously shared _stack_top). FIQ reuses UND slot. */
    _stack_irq_top = _stack_top - 512;
    _stack_abt_top = _stack_irq_top - 128;
    _stack_und_top = _stack_abt_top - 128;
}
ASSERT((_stack_und_top - _noinit_end) >= 1024, "Insufficient SVC stack budget (disjoint mode carves)");
ASSERT(_start == 0x1000A5B0, ".text start drifted from GFH entry (alignment bug class)");
