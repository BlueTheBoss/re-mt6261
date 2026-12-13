#include <stddef.h>
#include "hal/irq.h"
#include "hal/mt6261.h"
#include "hal/usb_serial.h"
#include "hal/lcd.h"
#include "services/log.h"

/* FreeRTOS tick ISR - defined in kernel/port/port.c */
extern void vPortTickISR(void);

/* ---- Vector table at 0x0 (installed by irq_init) ----
 *
 * Each entry: LDR PC, [PC, #offset]  (ARMv5, 4-byte aligned, 8 words)
 * The absolute handler addresses follow the 8 instructions.
 *
 * Layout (32 bytes instructions + 32 bytes addresses = 64 bytes total):
 *   0x00: ldr pc, [pc, #24]   -> reset (unused after boot)
 *   0x04: ldr pc, [pc, #24]   -> undef_handler
 *   0x08: ldr pc, [pc, #24]   -> swi_handler
 *   0x0C: ldr pc, [pc, #24]   -> prefetch_abort_handler
 *   0x10: ldr pc, [pc, #24]   -> data_abort_handler
 *   0x14: ldr pc, [pc, #24]   -> reserved_handler
 *   0x18: ldr pc, [pc, #24]   -> irq_handler
 *   0x1C: ldr pc, [pc, #24]   -> fiq_handler
 *   0x20..0x3C: 8 word addresses
 *
 * We install this at 0x00000000 (PSRAM window when EMI_REMAP = 3).
 */

#if defined(FLASH_BUILD)

/* Forward declarations of C handlers. Non-static + used: they are
 * referenced only from inline asm, which LTO cannot see; a static
 * definition can be dropped (undefined reference from the thunk). */
__attribute__((used, noinline)) void swi_handler_c(void);
__attribute__((used, noinline)) void irq_handler_c(void);
__attribute__((used, noinline)) void fiq_handler_c(void);

/* Per-source ISRs (non-static, declared in irq.h) */
void gpt_tick_isr(void);
extern void fault_entry(void);  /* boot/start.S: crash_rec + WDT reset */
void usb_isr(void);
void lcd_dma_isr(void);

/* Assembly thunk that saves context and calls the C handler */
__attribute__((naked)) static void swi_handler(void) {
    /* SWI: LR already points at the NEXT instruction (unlike IRQ/exceptions),
     * so the return is `mov pc, lr` — `subs pc,lr,#4` re-executed the SWI forever. */
    __asm__ volatile (
        ".arm\n"
        "stmfd sp!, {r0-r3, r12, lr}\n"
        "bl swi_handler_c\n"
        "ldmfd sp!, {r0-r3, r12, lr}\n"
        "movs pc, lr\n"
        ".thumb\n"
    );
}

__attribute__((naked)) static void irq_handler(void) {
    __asm__ volatile (
        ".arm\n"
        "stmfd sp!, {r0-r3, r12, lr}\n"
        "bl irq_handler_c\n"
        "ldmfd sp!, {r0-r3, r12, lr}\n"
        "subs pc, lr, #4\n"
        ".thumb\n"
    );
}

__attribute__((naked)) static void fiq_handler(void) {
    __asm__ volatile (
        ".arm\n"
        "stmfd sp!, {r0-r3, r12, lr}\n"
        "bl fiq_handler_c\n"
        "ldmfd sp!, {r0-r3, r12, lr}\n"
        "subs pc, lr, #4\n"
        ".thumb\n"
    );
}

/* ---- Vector table data (installed at 0x0) ---- */
/* NOTE: no aligned(32) here — it bumps .text past the GFH entry
 * point (0x1000A5B0) in flash builds, shifting every literal pool. */
static const uint32_t vector_table[16] = {
    /* Instructions: ldr pc, [pc, #24] = 0xE59FF018 */
    0xE59FF018,  /* 0x00 Reset (unused after boot) */
    0xE59FF018,  /* 0x04 Undefined */
    0xE59FF018,  /* 0x08 SWI */
    0xE59FF018,  /* 0x0C Prefetch Abort */
    0xE59FF018,  /* 0x10 Data Abort */
    0xE59FF018,  /* 0x14 Reserved */
    0xE59FF018,  /* 0x18 IRQ */
    0xE59FF018,  /* 0x1C FIQ */
    /* Addresses (will be patched at runtime to point to our handlers) */
    0, 0, 0, 0, 0, 0, 0, 0
};

/* ---- IRQ handler dispatch ----
 * The CIRQ controller provides IRQ_STA2 which gives the binary-coded
 * IRQ source number. We dispatch to registered handlers.
 */

static void (*gpt_handler)(void) = 0;
#ifndef RAM_SCHED_TEST
static void (*usb_handler)(void) = 0;
static void (*lcd_dma_handler)(void) = 0;

/* Simple event queue for ISR -> main loop */
#define EV_QUEUE_SIZE 16
static volatile ev_t ev_queue[EV_QUEUE_SIZE];   /* published via volatile head: queue must be volatile too */
static volatile uint8_t ev_head = 0, ev_tail = 0;
#endif

volatile uint32_t gpt_irq_cnt = 0u;   /* DIAG: GPT IRQ dispatch count */
static int irq_dispatch(uint32_t src) {
    switch (src) {
        case IRQ_GPT_CODE:   /* 0x17; 0x12 hedge removed (that code is IRQ_SIM_CODE) */
            gpt_irq_cnt++;
            if (gpt_handler) { gpt_handler(); return 1; }
            return 0;
#ifndef RAM_SCHED_TEST
        case IRQ_USB_CODE:
            if (usb_handler) { usb_handler(); return 1; }
            return 0;
        case IRQ_LCD_CODE:
            if (lcd_dma_handler) { lcd_dma_handler(); return 1; }
            return 0;
#endif
        default:
            return 0;
    }
}

/* C entry points for the assembly thunks */
__attribute__((used, noinline)) void swi_handler_c(void) {
    /* SWI used for FreeRTOS context switch in Phase C */
}

__attribute__((used, noinline)) void irq_handler_c(void) {
    uint32_t raw;
    uint32_t guard = 64u;
    while (guard-- != 0u && ((raw = IRQ_STA2) & NOIRQ) == 0u) {
        uint32_t src = raw & IRQMASK;
        if (!irq_dispatch(src)) {
            /* Mask unhandled IRQ source so a level-triggered storm cannot lock up. */
            if (src < 32u) IRQ_MASK_SET0 = (1u << src);
            else if (src < 64u) IRQ_MASK_SET1 = (1u << (src - 32u));
        }
        IRQ_EOI2 = src;
    }
}

__attribute__((used, noinline)) void fiq_handler_c(void) {
    /* FIQ is never routed/unmasked in this build (FSEL cleared at init);
     * handler kept as a harmless sink. (Was writing IRQ_EOI2 — the IRQ
     * ack register — for FIQ sources: wrong register, latent.) */
    uint32_t raw = FIQ_STA2;
    (void)raw;
}

/* ---- Per-source ISRs ----

 * These are non-static so main.c can reference them at registration time. */

/* GPT1 tick ISR: fires every ~5 ms.  GPT1_TO is read-clear, so reading
 * GPT_STA acknowledges the interrupt.  Drives the FreeRTOS tick. */
void gpt_tick_isr(void) {
    (void)GPT_STA;                  /* read-clear GPT1_TO */
    vPortTickISR();                 /* FreeRTOS tick: may trigger context switch */
}

#ifndef RAM_SCHED_TEST
/* USB ISR: services EP0 control transfers and EP1 OUT receive (without blocking flush). */
void usb_isr(void) {
    usb_service();
    ev_push(EV_USB_RX, 0);
}

/* LCD-DMA ISR: acknowledge LCD_INTSTAT and push EV_LCD_DMA_DONE. */
void lcd_dma_isr(void) {
    (void)LCD_INTSTAT;
    ev_push(EV_LCD_DMA_DONE, 0);
}
#endif

/* ---- Public API ---- */

extern void _start(void);
extern void fault_entry(void);

#ifdef IRQ_DEBUG
#define irq_dbg(...) usb_printf(__VA_ARGS__)
#else
#define irq_dbg(...) ((void)0)
#endif

/* Copy PSRAM-resident code (.psram_text) from its flash load image.
 * Idempotent; the caller must have mapped bank 0 (or we map it here).
 * No cache maintenance is needed: start.S disables the AHB cache and
 * nothing re-enables it, and no instruction is fetched from
 * .psram_text before this copy. Empty section in default builds:
 * the loop is a no-op. */
void psram_code_load(void) {
    static uint8_t done = 0u;
    if (done) return;
    done = 1u;
    EMI_REMAP = (uint16_t)((EMI_REMAP & ~3u) | 3u);
#ifndef RAM_SCHED_TEST
    {
        extern uint32_t _psram_text_load, _psram_text_start, _psram_text_end;
        uint32_t *src = &_psram_text_load;
        uint32_t *dst = &_psram_text_start;
        while (dst < &_psram_text_end) {
            *dst++ = *src++;
        }
    }
#endif
}

void irq_init(void) {
    uint32_t saved = hal_irq_save();
    irq_dbg("[IRQ] enter mode=%04X\n", (uint32_t)EMI_REMAP);
    EMI_REMAP = (uint16_t)((EMI_REMAP & ~3u) | 3u);
    irq_dbg("[IRQ] remapped mode=%04X\n", (uint32_t)EMI_REMAP);

#ifndef RAM_SCHED_TEST
    psram_code_load();
#endif

    uint32_t vec_addr = 0u;
    __asm__ volatile("" : "+r"(vec_addr));
    volatile uint32_t *vt = (volatile uint32_t *)(uintptr_t)vec_addr;
    for (uint32_t i = 0u; i < 8u; i++) {
        vt[i] = vector_table[i];
    }
    vt[8]  = (uint32_t)_start & ~1u;
    vt[9]  = (uint32_t)fault_entry & ~1u;
    vt[10] = (uint32_t)swi_handler & ~1u;
    vt[11] = (uint32_t)fault_entry & ~1u;
    vt[12] = (uint32_t)fault_entry & ~1u;
    vt[13] = (uint32_t)fault_entry & ~1u;
    vt[14] = (uint32_t)irq_handler & ~1u;
    vt[15] = (uint32_t)fiq_handler & ~1u;
    irq_dbg("[IRQ] vectors\n");

    /* 3. Initialize CIRQ controller (from DZ09 NVIC_Initialize) */
    IRQ_MASK_SET0 = IRQ_MASK0_ALL;
    IRQ_MASK_SET1 = IRQ_MASK1_ALL;
    EINT_MASK_SET = EINT_MASK_ALL;
    EINT_D0EN = 0;

    ADIE_EINT_MASK_SET = ADIE_EINT_MASK_ALL;
    ADIE_EINT_D0EN = 0;

    irq_dbg("[IRQ] cirq sta=%08X\n", (uint32_t)IRQ_STA2);
    {
        uint32_t raw;
        uint32_t guard = 64u;
        while (guard-- != 0u && ((raw = IRQ_STA2) & NOIRQ) == 0u) {
            IRQ_EOI2 = raw & IRQMASK;
        }
        (void)raw;
    }
    for (uint32_t g = 0u; g < 64u && (ADIE_EINT_STATUS & 0x03u) != 0u; g++) {
        ADIE_EINT_INTACK = (uint16_t)(ADIE_EINT_STATUS & 0x03u);
    }
    EINT_INTACK = EINT_MASK_ALL;
    ADIE_EINT_INTACK = ADIE_EINT_MASK_ALL;

    irq_dbg("[IRQ] cleared sta=%08X\n", (uint32_t)IRQ_STA2);
    GPT1_CON = 0u;                       /* disable while configuring */
    GPT1_PS &= ~0xFu;
    GPT1_DAT = 80u;                      /* ~5 ms period at POR prescaler */
    GPT_STA;                             /* read-clear any pending GPT1_TO */
    GPT1_CON = GPT_ARepeat | GPT_Enable; /* start auto-repeating */
    irq_dbg("[IRQ] gpt-started\n");
    hal_irq_restore(saved);
}

/* Interrupt mask control via port.c naked helpers (the old inline
 * ".arm"-switch asm here was the same pattern that wedged boot in
 * os_log — see portmacro.h). */
extern void portEnableInterrupts(void);
extern uint32_t portSetInterruptMask(void);

void irq_enable(void) {
    portEnableInterrupts();
}

void irq_disable(void) {
    (void)portSetInterruptMask();
}

void irq_register_gpt(void (*fn)(void)) {
    uint32_t saved = hal_irq_save();
    gpt_handler = fn;
    IRQ_SENS_SET0 = (1u << IRQ_GPT_CODE);  /* level-sensitive (stock SetSensitivity writes SENS_SET) */
    IRQ_MASK_CLR0 = (1u << IRQ_GPT_CODE);
    IRQ_FSEL0 &= ~(1u << IRQ_GPT_CODE);  /* IRQ mode, not FIQ */
    hal_irq_restore(saved);
}

#ifndef RAM_SCHED_TEST
void irq_register_usb(void (*fn)(void)) {
    uint32_t saved = hal_irq_save();
    usb_handler = fn;
    IRQ_SENS_SET0 = (1u << IRQ_USB_CODE);
    IRQ_MASK_CLR0 = (1u << IRQ_USB_CODE);
    IRQ_FSEL0 &= ~(1u << IRQ_USB_CODE);
    hal_irq_restore(saved);
}

void irq_register_lcd_dma(void (*fn)(void)) {
    uint32_t saved = hal_irq_save();
    lcd_dma_handler = fn;
    IRQ_SENS_SET0 = (1u << IRQ_LCD_CODE);
    IRQ_MASK_CLR0 = (1u << IRQ_LCD_CODE);
    IRQ_FSEL0 &= ~(1u << IRQ_LCD_CODE);
    hal_irq_restore(saved);
}

uint8_t ev_push(ev_type_t type, uint32_t data) {
    uint32_t saved = hal_irq_save();
    uint8_t next = (ev_head + 1u) % EV_QUEUE_SIZE;
    if (next == ev_tail) {
        hal_irq_restore(saved);
        return 0;  /* full */
    }
    ev_queue[ev_head].type = type;
    ev_queue[ev_head].data = data;
    __asm__ volatile ("" ::: "memory");
    ev_head = next;
    hal_irq_restore(saved);
    return 1;
}

uint8_t ev_pop(ev_t *out) {
    if (out == NULL) return 0;
    uint32_t saved = hal_irq_save();
    if (ev_head == ev_tail) {
        hal_irq_restore(saved);
        return 0;  /* empty */
    }
    *out = ev_queue[ev_tail];
    ev_tail = (ev_tail + 1u) % EV_QUEUE_SIZE;
    hal_irq_restore(saved);
    return 1;
}
#endif

#endif /* FLASH_BUILD */
