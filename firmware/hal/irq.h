#ifndef IRQ_H
#define IRQ_H

#include <stdint.h>

/* Minimal IRQ dispatcher for Phase B.
 * Provides:
 *   - Vector table installation at 0x0 (requires EMI_REMAP = 3)
 *   - IRQ controller initialization
 *   - Registration of handlers for GPT, USB, LCD DMA
 *   - Simple event queue for deferring work to main loop
 *
 * ARM7EJ-S vector table at 0x0 (32 bytes, 8 entries):
 *   0x00  Reset
 *   0x04  Undefined Instruction
 *   0x08  SWI (Supervisor Call)
 *   0x0C  Prefetch Abort
 *   0x10  Data Abort
 *   0x14  Reserved
 *   0x18  IRQ
 *   0x1C  FIQ
 *
 * Each entry is an LDR PC, [PC, #offset] loading a 32-bit absolute address.
 * The table must live at 0x0 (or VBAR if available; ARM7 has no VBAR).
 */

#if defined(FLASH_BUILD)

/* Event types for the interrupt-to-main queue */
typedef enum {
    EV_NONE = 0,
    EV_GPT_TICK,
    EV_USB_RX,
    EV_USB_LINE,
    EV_LCD_DMA_DONE,
    EV_KEYPAD,
    EV_COUNT
} ev_type_t;

typedef struct {
    ev_type_t type;
    uint32_t  data;
} ev_t;

/* Public API */
void irq_init(void);                    /* Install vector table @ 0x0, init CIRQ */
void irq_enable(void);                  /* CPSR I-bit clear */
void irq_disable(void);                 /* CPSR I-bit set */
/* Map PSRAM (EMI_REMAP=3) and copy .psram_text from flash once.
 * Idempotent; called by irq_init() and by ui_core_init() (which runs
 * earlier in main). */
void psram_code_load(void);

void irq_register_gpt(void (*fn)(void));
void irq_register_usb(void (*fn)(void));
void irq_register_lcd_dma(void (*fn)(void));

/* ISRs referenced by main.c at registration time */
void gpt_tick_isr(void);
void usb_isr(void);
void lcd_dma_isr(void);

/* Event queue (single-producer from ISR, single-consumer from main loop) */
uint8_t ev_push(ev_type_t type, uint32_t data);
uint8_t ev_pop(ev_t *out);

#endif /* FLASH_BUILD */

#endif /* IRQ_H */
