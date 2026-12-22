OUTPUT_FORMAT("elf32-littlearm")
OUTPUT_ARCH(arm)

ENTRY(_start)

MEMORY
{
    FLASH (rx) : ORIGIN = 0x1000A5B0, LENGTH = 0x001F1A50   /* ends 0x1FC000: settings pool below PSL lock @ 0x200000 */
    /* MT6261 BROM SYSRAM ceiling is 0x7000B000 */
    SRAM  (rwx) : ORIGIN = 0x70008000, LENGTH = 0x00003000
    /* PSRAM window (EMI_REMAP=3, see docs/HARDWARE_NOTES.md §10): UI
     * backbuffer/snapshot live here. Avoids 0x0 (vectors) and the top
     * 20 KB staging area at 0x3FB000. Visible only after irq_init()
     * (or a lazy EMI_REMAP=3) remaps bank 0 to PSRAM. */
    PSRAM (rw)  : ORIGIN = 0x00080000, LENGTH = 0x00280000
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

    /* PSRAM-resident CODE: must keep executing while the SPI NOR is
     * busy (SFI write driver), so it cannot live in XIP flash and costs
     * no SRAM. Copied flash -> PSRAM by irq_init() after EMI_REMAP=3. */
    .psram_text : {
        _psram_text_start = .;
        *(.psram_text .psram_text.*)
        . = ALIGN(4);
        _psram_text_end = .;
    } > PSRAM AT > FLASH
    _psram_text_load = LOADADDR(.psram_text);

    /* NOLOAD PSRAM buffers (UI backbuffer/snapshot/scratch): not zeroed
     * by start.S (it only clears the SRAM .bss span); ui_core_init()
     * memsets them after ensuring EMI_REMAP=3. */
    .psram_bss (NOLOAD) : {
        _psram_start = .;
        *(.psram_bss .psram_bss.*)
        . = ALIGN(16);
        _psram_end = .;
    } > PSRAM

    /* CPU-only framebuffer set (never a DMA target): kept in one
     * 4 KB-aligned block so the AHB cache can cover exactly these
     * arrays via an MPU region (main.c ahb cache setup) without
     * caching any neighbouring DMA buffer. */
    .psram_fb (NOLOAD) : {
        . = ALIGN(4096);
        _psram_fb_start = .;
        *(.psram_fb .psram_fb.*)
        . = ALIGN(4096);
        _psram_fb_end = .;
    } > PSRAM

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
    /* Per-mode stacks carved below _stack_top (ARM stacks grow downward).
     * FIQ reuses the UND slot; SVC sits strictly below UND. */
    _stack_irq_top = _stack_top;
    _stack_abt_top = _stack_irq_top - 512;
    _stack_und_top = _stack_abt_top - 128;
    _stack_svc_top = _stack_und_top - 128;

    /DISCARD/ : {
        *(.ARM.exidx* .ARM.extab*)
    }
}
ASSERT(_stack_svc_top >= _noinit_end && (_stack_svc_top - _noinit_end) >= 1024, "Insufficient SVC stack budget (disjoint mode carves)");
ASSERT(_start == 0x1000A5B0, ".text start drifted from GFH entry (alignment bug class)");
ASSERT(_psram_end <= 0x003FB000, "PSRAM buffers overrun into modem staging area (top 20 KB)");
ASSERT(_psram_fb_end <= 0x003FB000, "PSRAM framebuffer block overruns modem staging area");
