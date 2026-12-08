#include "hal/irq.h"
#include "hal/mt6261.h"
#include "hal/usb_serial.h"
#include "hal/lcd.h"
#include "services/log.h"

#include "FreeRTOS.h"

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

/* Forward declarations of C handlers */
static void undef_handler_c(void);
static void swi_handler_c(void);
static void prefetch_abort_handler_c(void);
static void data_abort_handler_c(void);
static void reserved_handler_c(void);
static void irq_handler_c(void);
static void fiq_handler_c(void);

/* Per-source ISRs (non-static, declared in irq.h) */
void gpt_tick_isr(void);
void usb_isr(void);
void lcd_dma_isr(void);

/* Assembly thunk that saves context and calls the C handler */
__attribute__((naked)) static void undef_handler(void) {
    __asm__ volatile (
        ".arm\n"
        "stmfd sp!, {r0-r3, r12, lr}\n"
        "bl undef_handler_c\n"
        "ldmfd sp!, {r0-r3, r12, lr}\n"
        "subs pc, lr, #4\n"
        ".thumb\n"
    );
}

__attribute__((naked)) static void swi_handler(void) {
    __asm__ volatile (
        ".arm\n"
        "stmfd sp!, {r0-r3, r12, lr}\n"
        "bl swi_handler_c\n"
        "ldmfd sp!, {r0-r3, r12, lr}\n"
        "subs pc, lr, #4\n"
        ".thumb\n"
    );
}

__attribute__((naked)) static void prefetch_abort_handler(void) {
    __asm__ volatile (
        ".arm\n"
        "stmfd sp!, {r0-r3, r12, lr}\n"
        "bl prefetch_abort_handler_c\n"
        "ldmfd sp!, {r0-r3, r12, lr}\n"
        "subs pc, lr, #4\n"
        ".thumb\n"
    );
}

__attribute__((naked)) static void data_abort_handler(void) {
    __asm__ volatile (
        ".arm\n"
        "sub lr, lr, #8\n"
        "stmfd sp!, {r0-r3, r12, lr}\n"
        "bl data_abort_handler_c\n"
        "ldmfd sp!, {r0-r3, r12, lr}\n"
        "subs pc, lr, #4\n"
        ".thumb\n"
    );
}

__attribute__((naked)) static void reserved_handler(void) {
    __asm__ volatile (
        ".arm\n"
        "stmfd sp!, {r0-r3, r12, lr}\n"
        "bl reserved_handler_c\n"
        "ldmfd sp!, {r0-r3, r12, lr}\n"
        "subs pc, lr, #4\n"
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
static const uint32_t vector_table[16] __attribute__((aligned(32))) = {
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
static void (*usb_handler)(void) = 0;
static void (*lcd_dma_handler)(void) = 0;

/* Simple event queue for ISR -> main loop */
#define EV_QUEUE_SIZE 16
static ev_t ev_queue[EV_QUEUE_SIZE];
static volatile uint8_t ev_head = 0, ev_tail = 0;

static void irq_dispatch(uint32_t src) {
    switch (src) {
        case IRQ_GPT_CODE:
            if (gpt_handler) gpt_handler();
            break;
        case IRQ_USB_CODE:
            if (usb_handler) usb_handler();
            break;
        case IRQ_LCD_CODE:
            if (lcd_dma_handler) lcd_dma_handler();
            break;
        default:
            break;
    }
}

/* C entry points for the assembly thunks */
__attribute__((used, noinline)) static void undef_handler_c(void) {
    os_log("FAULT", "Undefined instruction");
    while (1);
}

__attribute__((used, noinline)) static void swi_handler_c(void) {
    /* SWI used for FreeRTOS context switch in Phase C */
}

__attribute__((used, noinline)) static void prefetch_abort_handler_c(void) {
    os_log("FAULT", "Prefetch abort");
    while (1);
}

__attribute__((used, noinline)) static void data_abort_handler_c(void) {
    os_log("FAULT", "Data abort");
    while (1);
}

__attribute__((used, noinline)) static void reserved_handler_c(void) {
    os_log("FAULT", "Reserved exception");
    while (1);
}

__attribute__((used, noinline)) static void irq_handler_c(void) {
    uint32_t raw;
    uint32_t guard = 64u;
    while (guard-- != 0u && (raw = IRQ_STA2) != NOIRQ) {
        uint32_t src = raw & IRQMASK;
        irq_dispatch(src);
        IRQ_EOI2 = src;
    }
}

__attribute__((used, noinline)) static void fiq_handler_c(void) {
    uint32_t raw = FIQ_STA2;
    if (raw != NOFIQ) {
        IRQ_EOI2 = raw & IRQMASK;
    }
}

/* ---- Per-source ISRs ----

 * These are non-static so main.c can reference them at registration time. */

/* GPT1 tick ISR: fires every ~5 ms.  GPT1_TO is read-clear, so reading
 * GPT_STA acknowledges the interrupt.  Drives the FreeRTOS tick. */
void gpt_tick_isr(void) {
    (void)GPT_STA;                  /* read-clear GPT1_TO */
    vPortTickISR();                 /* FreeRTOS tick: may trigger context switch */
}

/* USB ISR: services EP0 control transfers, bus reset/suspend/resume,
 * and EP1 OUT receive.  Pushes EV_USB_RX when endpoint 1 has data. */
void usb_isr(void) {
    usb_service();
    if (usb_available()) {
        ev_push(EV_USB_RX, 0);
    }
}

/* LCD-DMA ISR stub: fires when LCD layer DMA completes.  Pushes
 * EV_LCD_DMA_DONE for the main loop to flip buffers. */
void lcd_dma_isr(void) {
    ev_push(EV_LCD_DMA_DONE, 0);
}

/* ---- Public API ---- */

extern void _start(void);
extern void fault_entry(void);

void irq_init(void) {
#ifdef RAM_SCHED_TEST
    extern void delay_ms(uint32_t ms);
    PMU_KPLED_CON0 = 0u;   /* BISECT: entry (dark, held) */
    delay_ms(700u);
    /* Ungate all peripheral clocks (EMI may be unclocked in the
     * download path; writes to an unclocked block can stall). */
    REG32(0xA0010320u) = 0xFFFFFFFFu;
    REG32(0xA0010324u) = 0xFFFFFFFFu;
    REG32(0xA0010328u) = 0xFFFFFFFFu;
    /* EMI transplant (flash-boot harvest): */
    REG32(0xA0050060u) = 0x00001001u;
    REG32(0xA0050070u) = 0x00000011u;
    REG32(0xA0050088u) = 0x00000001u;
    REG32(0xA0050090u) = 0x100F0010u;
    PMU_KPLED_CON0 = 3u;   /* BISECT: ungated+transplanted (lit, held) */
    delay_ms(700u);
#endif
    usb_printf("[IRQ] enter mode=%04X\n", (uint32_t)EMI_REMAP);
    /* NOTE: do NOT blind-write 0xA00500E0=0x001F0000 here. That register
     * is a BROM PSRAM delay-calibration field (step 1 of a sweep), not
     * an EMI enable; overwriting it can decalibrate PSRAM. In the
     * simple_da RAM-boot path nobody initializes EMI timing — the fix
     * is transplanting the flash-boot EMI register state (harvest via
     * console `pA00500xx`), see docs/STOCK_RE.md §14.2 / overnight log. */
/* EMI transplant DISABLED (bisect): writing 0xA0050060/70/88/90 in
 * the download path appears to stall the bus before any print
 * (device stayed in BROM enumerate flap). Suspect the EMI block is
 * unclocked at that point. Re-enable behind a clock-gate ungate
 * once identified. Harvest values: +60=0x1001 +70=0x11 +88=0x1
 * +90=0x100F0010 (docs/OVERNIGHT.md). */
    /* 1. Ensure PSRAM is mapped at 0x0 (EMI_REMAP = 3), preserving other bits. */
    EMI_REMAP = (uint16_t)((EMI_REMAP & ~3u) | 3u);
#ifdef RAM_SCHED_TEST
    PMU_KPLED_CON0 = 0u;   /* BISECT: remapped (dark) */
    delay_ms(700u);
#endif
    usb_printf("[IRQ] remapped mode=%04X\n", (uint32_t)EMI_REMAP);

    /* 2. Install vector instructions, then patch handler addresses.
     * Naked thunk bodies are ARM code in a Thumb TU (odd symbols), so
     * clear bit0 on every slot or LDR PC enters Thumb and garbles them. */
    /* volatile + opaque address are LOAD-BEARING: a store through a
     * provably-null pointer is UB and GCC deletes the whole copy
     * (proven in fw_ram_sched.bin: STR r5,[r5] + UDF, no wrote0 —
     * even with volatile alone, GCC folds the known-null address).
     * The empty asm makes the address unprovable to the optimizer. */
    uint32_t vec_addr = 0u;
    __asm__ volatile("" : "+r"(vec_addr));
    volatile uint32_t *vt = (volatile uint32_t *)(uintptr_t)vec_addr;
    usb_printf("[IRQ] pre-copy\n");
    vt[0] = vector_table[0];
#ifdef RAM_SCHED_TEST
    PMU_KPLED_CON0 = 3u;   /* BISECT: vt0 landed (lit, held) */
    delay_ms(700u);
#endif
    usb_printf("[IRQ] wrote0 v=%08X\n", (uint32_t)vt[0]);
    vt[1] = vector_table[1];
    usb_printf("[IRQ] wrote1\n");
    for (uint32_t i = 2u; i < 8u; i++) {
        vt[i] = vector_table[i];
    }
    usb_printf("[IRQ] copied\n");
    vt[8]  = (uint32_t)_start & ~1u;
    /* Fault vectors go to fault_entry (records crash_rec, WDT resets)
     * instead of parking forever in the C handlers. */
    vt[9]  = (uint32_t)fault_entry & ~1u;
    vt[10] = (uint32_t)swi_handler & ~1u;
    vt[11] = (uint32_t)fault_entry & ~1u;
    vt[12] = (uint32_t)fault_entry & ~1u;
    vt[13] = (uint32_t)fault_entry & ~1u;
    vt[14] = (uint32_t)irq_handler & ~1u;
    vt[15] = (uint32_t)fiq_handler & ~1u;
#ifdef RAM_SCHED_TEST
    PMU_KPLED_CON0 = 0u;   /* BISECT: vectors done (dark) */
#endif
    usb_printf("[IRQ] vectors\n");

    /* 3. Initialize CIRQ controller (from DZ09 NVIC_Initialize) */
    IRQ_MASK_SET0 = IRQ_MASK0_ALL;
    IRQ_MASK_SET1 = IRQ_MASK1_ALL;
    EINT_MASK_SET = EINT_MASK_ALL;
    EINT_D0EN = 0;

    ADIE_EINT_MASK_SET = ADIE_EINT_MASK_ALL;
    ADIE_EINT_D0EN = 0;

    for (uint32_t i = 0; i < 18; i++) {
        uint32_t sel_reg = CIRQ_BASE + 0x0200 + 4 * (i >> 2);
        REG32(sel_reg) = (REG32(sel_reg) & ~(0xFFu << (8 * (i & 3u)))) |
                         ((uint32_t)i << (8 * (i & 3u)));
    }

    usb_printf("[IRQ] cirq sta=%08X\n", (uint32_t)IRQ_STA2);
    /* 4. Clear any pending IRQs (compare raw status: NOIRQ is bit8,
     * outside IRQMASK, so masking first would loop forever).  Bounded:
     * if the idle readback is not exactly NOIRQ on this silicon, an
     * unbounded loop would hang boot (observed as CSTAGE freeze). */
    {
        uint32_t raw;
        uint32_t guard = 64u;
        while (guard-- != 0u && (raw = IRQ_STA2) != NOIRQ) {
            IRQ_EOI2 = raw & IRQMASK;
        }
        (void)raw;
    }
    for (uint32_t g = 0u; g < 64u && (ADIE_EINT_STATUS & 0x03u) != 0u; g++) {
        ADIE_EINT_INTACK = (uint16_t)(ADIE_EINT_STATUS & 0x03u);
    }
    EINT_INTACK = EINT_MASK_ALL;
    ADIE_EINT_INTACK = ADIE_EINT_MASK_ALL;

    usb_printf("[IRQ] cleared sta=%08X\n", (uint32_t)IRQ_STA2);
    /* 5. Configure GPT1 as a ~200 Hz periodic tick timer (5 ms period).
     * GPT1 clock = 16384 Hz with prescaler 0.  Match value = 16384/200 - 1 = 80.
     * Auto-reload so it fires continuously. */
    GPT1_CON = 0u;                       /* disable while configuring */
    GPT1_PS = 0u;                        /* prescaler 0 -> 16384 Hz input */
    GPT1_DAT = 80u;                      /* ~5 ms period */
    GPT_STA;                             /* read-clear any pending GPT1_TO */
    GPT1_CON = GPT_ARepeat | GPT_Enable; /* start auto-repeating */
    usb_printf("[IRQ] gpt-started\n");
}

void irq_enable(void) {
    /* ARMv5TEJ: MRS CPSR, clear I-bit, MSR back */
    __asm__ volatile (
        ".arm\n"
        "mrs r0, cpsr\n"
        "bic r0, r0, #0x80\n"   /* clear I-bit (bit 7) -> enable IRQ */
        "msr cpsr_c, r0\n"
        ".thumb\n"
    );
}

void irq_disable(void) {
    /* ARMv5TEJ: MRS CPSR, set I-bit, MSR back */
    __asm__ volatile (
        ".arm\n"
        "mrs r0, cpsr\n"
        "orr r0, r0, #0x80\n"   /* set I-bit (bit 7) -> disable IRQ */
        "msr cpsr_c, r0\n"
        ".thumb\n"
    );
}

void irq_register_gpt(void (*fn)(void)) {
    gpt_handler = fn;
    IRQ_SENS_SET0 = (1u << IRQ_GPT_CODE);  /* level-sensitive (stock SetSensitivity writes SENS_SET) */
    IRQ_MASK_CLR0 = (1u << IRQ_GPT_CODE);
    IRQ_FSEL0 &= ~(1u << IRQ_GPT_CODE);  /* IRQ mode, not FIQ */
}

void irq_register_usb(void (*fn)(void)) {
    usb_handler = fn;
    IRQ_SENS_SET0 = (1u << IRQ_USB_CODE);
    IRQ_MASK_CLR0 = (1u << IRQ_USB_CODE);
    IRQ_FSEL0 &= ~(1u << IRQ_USB_CODE);
}

void irq_register_lcd_dma(void (*fn)(void)) {
    lcd_dma_handler = fn;
    IRQ_SENS_SET0 = (1u << IRQ_LCD_CODE);
    IRQ_MASK_CLR0 = (1u << IRQ_LCD_CODE);
    IRQ_FSEL0 &= ~(1u << IRQ_LCD_CODE);
}

uint8_t ev_push(ev_type_t type, uint32_t data) {
    uint8_t next = (ev_head + 1u) % EV_QUEUE_SIZE;
    if (next == ev_tail) return 0;  /* full */
    ev_queue[ev_head].type = type;
    ev_queue[ev_head].data = data;
    ev_head = next;
    return 1;
}

uint8_t ev_pop(ev_t *out) {
    if (ev_head == ev_tail) return 0;  /* empty */
    *out = ev_queue[ev_tail];
    ev_tail = (ev_tail + 1u) % EV_QUEUE_SIZE;
    return 1;
}

#endif /* FLASH_BUILD */
