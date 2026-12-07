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

/* Critical section: disable IRQ by setting I-bit in CPSR */
#define portDISABLE_INTERRUPTS()   __asm__ volatile ( \
    ".arm\n" \
    "mrs r0, cpsr\n" \
    "orr r0, r0, #0x80\n" \
    "msr cpsr_c, r0\n" \
    ".thumb\n" \
    ::: "r0", "memory" )

#define portENABLE_INTERRUPTS()    __asm__ volatile ( \
    ".arm\n" \
    "mrs r0, cpsr\n" \
    "bic r0, r0, #0x80\n" \
    "msr cpsr_c, r0\n" \
    ".thumb\n" \
    ::: "r0", "memory" )

/* Enter critical section - returns previous mask state */
static inline uint32_t portSET_INTERRUPT_MASK(void) {
    uint32_t ulMask;
    __asm__ volatile (
        ".arm\n"
        "mrs %0, cpsr\n"
        "orr r0, %0, #0x80\n"
        "msr cpsr_c, r0\n"
        ".thumb\n"
        : "=r"(ulMask) : : "r0", "memory" );
    return ulMask;
}

static inline void portCLEAR_INTERRUPT_MASK(uint32_t ulMask) {
    __asm__ volatile (
        ".arm\n"
        "msr cpsr_c, %0\n"
        ".thumb\n"
        : : "r"(ulMask) : "memory" );
}

#define portENTER_CRITICAL()   do { \
                                    if (ulCriticalNesting == 0u) { \
                                        ulSavedInterruptMask = portSET_INTERRUPT_MASK(); \
                                    } \
                                    ulCriticalNesting++; \
                                    portDISABLE_INTERRUPTS(); } while(0)
#define portEXIT_CRITICAL()    do { if(--ulCriticalNesting == 0u) { \
                                    portCLEAR_INTERRUPT_MASK(ulSavedInterruptMask); } } while(0)

/* Context switch request via SWI (Thumb instruction, available on ARMv5TEJ) */
#define portYIELD() __asm__ volatile ( "swi #0" ::: "r0", "r1", "r2", "r3", "r12", "memory" )
#define portYIELD_FROM_ISR() portYIELD()

/* Tickless idle not used */
#define portSUPPRESS_TICKS_AND_SLEEP( xExpectedIdleTime ) (void)xExpectedIdleTime

/* The SWI number used for context switch */
#define portSWITCH_CONTEXT_SWI  0u

/* Critical section nesting (must be initialized to 0) */
extern volatile uint32_t ulCriticalNesting;
extern volatile uint32_t ulSavedInterruptMask;

/* ========================================================================
 *  Context switch macros (ARM mode - used in port.c assembly)
 * ======================================================================== */

/* Save context and switch to next task */
#define portSAVE_CONTEXT() \
    __asm__ volatile ( \
        ".arm\n" \
        "stmfd sp!, {r0-r14, lr}^\n" \
        "nop\n" \
        "sub lr, lr, #4\n" \
        ".thumb\n" \
        : : : "memory" )

/* Restore context of next task */
#define portRESTORE_CONTEXT() \
    __asm__ volatile ( \
        ".arm\n" \
        "ldmfd sp, {r0-r12, lr}^\n" \
        "add sp, sp, #60\n" \
        "nop\n" \
        ".thumb\n" \
        : : : "memory" )

#endif /* PORTMACRO_H */
