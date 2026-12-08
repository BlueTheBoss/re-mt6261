#ifndef PORTMACRO_H
#define PORTMACRO_H

#include <stdint.h>

/* ========================================================================
 *  ARM7EJ-S (ARMv5TEJ) port macros
 *  Context switch via SWI (#0) instruction.  SWI handler saves/restores
 *  full CPU context (r0-r12, lr, spsr, cpsr).
 *  All inline assembly uses .arm/.thumb wrappers because the build is
 *  -mthumb but MRS/MSR/STMFD/LDMFD are ARM instructions.
 * ======================================================================== */

/* Stack grows down on ARM */
#define portSTACK_GROWTH      -1
#define portBYTE_ALIGNMENT    8u
#define portBYTE_ALIGNMENT_MASK (0x0007u)

/* Critical section helpers are NAKED FUNCTIONS in port.c.
 * The previous inline ".arm"-switch asm versions wedged the boot
 * (same failure as the os_log asm incident — mode-switch inline
 * asm inside ordinary Thumb C functions breaks under LTO here).
 * Naked whole-function asm (like vPortSWIHandler) is proven. */
extern uint32_t portSetInterruptMask(void);
extern void portClearInterruptMask(uint32_t ulMask);
extern void portEnableInterrupts(void);

#define portDISABLE_INTERRUPTS()   ((void)portSetInterruptMask())
#define portENABLE_INTERRUPTS()    portEnableInterrupts()
#define portSET_INTERRUPT_MASK()   portSetInterruptMask()
#define portCLEAR_INTERRUPT_MASK(x) portClearInterruptMask(x)

#define portENTER_CRITICAL()   do { \
                                    if (ulCriticalNesting == 0u) { \
                                        ulSavedInterruptMask = portSET_INTERRUPT_MASK(); \
                                    } \
                                    ulCriticalNesting++; \
                                    portDISABLE_INTERRUPTS(); } while(0)
#define portEXIT_CRITICAL()    do { \
                                    if (ulCriticalNesting > 0u) { \
                                        if (--ulCriticalNesting == 0u) { \
                                            portCLEAR_INTERRUPT_MASK(ulSavedInterruptMask); \
                                        } \
                                    } else { \
                                        g_critical_underflow++; \
                                    } } while(0)

/* Context switch request via SWI (Thumb instruction, available on ARMv5TEJ) */
#define portYIELD() do { \
                                    if (ulCriticalNesting != 0u) { g_yield_in_critical++; } \
                                    __asm__ volatile ( "swi #0" ::: "r0", "r1", "r2", "r3", "r12", "lr", "memory" ); \
                                } while (0)

/* Tickless idle not used */
#define portSUPPRESS_TICKS_AND_SLEEP( xExpectedIdleTime ) (void)xExpectedIdleTime

/* The SWI number used for context switch */
#define portSWITCH_CONTEXT_SWI  0u

/* Critical section nesting (must be initialized to 0) */
extern volatile uint32_t ulCriticalNesting;
extern volatile uint32_t ulSavedInterruptMask;
typedef struct {
    uint32_t total;
    uint32_t free_bytes;
    uint32_t used_bytes;
    uint32_t largest_free;
    uint32_t min_free_ever;
    uint32_t allocs;
    uint32_t alloc_fails;
    uint32_t frees;
    uint32_t invalid_frees;
} heap_stats_t;
void portHeapStats(heap_stats_t *out);
uint32_t portHeapWalkOk(void);
extern volatile uint32_t g_critical_underflow;   /* DIAG (audit P1-2 phase 1) */
extern volatile uint32_t g_yield_in_critical;    /* DIAG (audit P1-2 phase 1) */

/* ========================================================================
 *  Context switch macros (ARM mode - used in port.c assembly)
 * ======================================================================== */

/* Save context and switch to next task */

/* (portRESTORE_CONTEXT removed: dead macro, frame size mismatched the real handler.) */

#endif /* PORTMACRO_H */
