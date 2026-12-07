#include <stdint.h>
#include "FreeRTOS.h"
#include "task.h"
#include "portmacro.h"
#include "hal/mt6261.h"

/* ========================================================================
 *  ARM7EJ-S port layer (port-specific only)
 *  Scheduler code lives in tasks.c
 * ======================================================================== */

/* Critical section nesting */
volatile uint32_t ulCriticalNesting = 0u;
volatile uint32_t ulSavedInterruptMask = 0u;

/* Current TCB pointer (declared extern in tasks.c) */
extern volatile tskTCB *volatile pxCurrentTCB;

/* Scheduler running flag (defined in tasks.c) */
extern volatile BaseType_t xSchedulerRunning;

/* ========================================================================
 *  SWI handler - naked assembly context switch
 *  Called via "swi #0" from portYIELD()
 * ======================================================================== */

/* Tasks run in SVC mode (same mode as main).  This keeps sp/lr single-banked:
 * SWI save/restore is a plain stmfd/ldmfd pair on the yielding task's stack,
 * and the saved lr is the SWI exception return address (next Thumb instr).
 * All context-switch assembly is in one naked asm block so no C prologue
 * can disturb r0-r12/lr between entry and save. */
__attribute__((naked, used)) void vPortSWIHandler(void) {
    __asm__ volatile (
        ".arm\n"
        "stmfd sp!, {r0-r12, lr}\n"
        "ldr r0, =pxCurrentTCB\n"
        "ldr r0, [r0]\n"
        "str sp, [r0]\n"
        "mrs r1, cpsr\n"
        "bic r1, r1, #0x80\n"          /* IRQ on: tick must fire while waiting for a ready task */
        "msr cpsr_c, r1\n"
        "bl vTaskSwitchContext\n"
        "ldr r0, =pxCurrentTCB\n"
        "ldr r0, [r0]\n"
        "ldr sp, [r0]\n"
        "ldmfd sp!, {r0-r12, lr}\n"
        "movs pc, lr\n"
        ".ltorg\n"
        ".thumb\n"
        ::: "memory");
}

/* ========================================================================
 *  Stack initialisation for a new task
 * ======================================================================== */

StackType_t *pxPortInitialiseStack(StackType_t *pxTopOfStack,
                                   TaskFunction_t pxTaskCode,
                                   void *pvParameters) {
    pxTopOfStack--; *pxTopOfStack = (StackType_t)pxTaskCode;    /* lr = task_entry */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0xDEADBEEFu;   /* r12 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0xCCCCCCCCu;   /* r11 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0xBBBBBBBBu;   /* r10 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0xAAAAAAAAu;   /* r9 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0x99999999u;   /* r8 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0x88888888u;   /* r7 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0x77777777u;   /* r6 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0x66666666u;   /* r5 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0x55555555u;   /* r4 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0x44444444u;   /* r3 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0x33333333u;   /* r2 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0x22222222u;   /* r1 */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)pvParameters;  /* r0 */

    return pxTopOfStack;
}

/* ========================================================================
 *  Start first task (called by vTaskStartScheduler in tasks.c)
 * ======================================================================== */

__attribute__((naked, used)) void vPortStartFirstTask(void) {
    __asm__ volatile (
        ".arm\n"
        "ldr r0, =pxCurrentTCB\n"
        "ldr r0, [r0]\n"
        "ldr sp, [r0]\n"
        "mov r1, #0x33\n"           /* SPSR: SVC mode (0x13) + Thumb (0x20), IRQ/FIQ on */
        "msr spsr, r1\n"
        "ldmfd sp!, {r0-r12, lr}\n"
        "movs pc, lr\n"
        ".ltorg\n"
        ".thumb\n"
        ::: "memory");
}

/* ========================================================================
 *  Memory (simple static heap)
 * ======================================================================== */

static uint8_t ucHeap[ configTOTAL_HEAP_SIZE ] __attribute__((aligned(8)));
static uint16_t usHeapNext = 0u;

void *pvPortMalloc(size_t xWantedSize) {
    uint8_t *p = NULL;
    uint32_t size = (uint32_t)((xWantedSize + 7u) & ~7u);  /* 8-byte align every block */
    portENTER_CRITICAL();
    if (((uint32_t)usHeapNext + size) <= (uint32_t)configTOTAL_HEAP_SIZE) {
        p = &ucHeap[usHeapNext];
        usHeapNext = (uint16_t)(usHeapNext + (uint16_t)size);
    }
    portEXIT_CRITICAL();
    return p;
}

void vPortFree(void *pv) {
    (void)pv;
}

/* ========================================================================
 *  Interrupt dispatch
 * ======================================================================== */

/* Called from hal/irq.c IRQ handler for GPT tick.
 * NOTE: this must NOT yield/switch here.  A SWI taken inside the IRQ
 * handler would resume the next task with the IRQ-mode SPSR/stack.
 * Instead the tick only wakes due tasks; the switch happens on the next
 * vTaskDelay() from task context, which picks the highest ready task. */
extern BaseType_t xTaskIncrementTick(void);
void vPortTickISR(void) {
    /* GPT1 IRQ is acknowledged by the caller (GPT_STA read).  Tick
     * advancement is done by GPT4 polling in vTaskSwitchContext's
     * all-delayed wait, so do not increment here (would double-count
     * on systems where GPT1 delivery works). */
    (void)xTaskIncrementTick;
}

/* Install SWI handler address in vector table at 0x28.
 * Handler body is ARM code in a Thumb-compiled TU, so its symbol is odd;
 * clear bit0 so LDR PC enters ARM state, not Thumb. */
void vPortInstallSWIHandler(void) {
    uint32_t *vt = (uint32_t *)0x00000000;
    vt[10] = (uint32_t)vPortSWIHandler & ~1u;
}
