OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)

ENTRY(_start)

MEMORY
{
    FLASH (rx) : ORIGIN = 0x1000A5B0, LENGTH = 0x002AA250
    /* MT6261 BROM SYSRAM ceiling is 0x7000B000 */
    SRAM  (rw) : ORIGIN = 0x70008000, LENGTH = 0x00003000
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

    _stack_top = ORIGIN(SRAM) + LENGTH(SRAM);
}
