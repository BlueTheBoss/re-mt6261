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

/* First-fit heap with free-list + coalescing (replaces the old
 * bump allocator whose vPortFree leaked every block).
 * Block header (8 bytes, at block start inside ucHeap):
 *   word0: total block size in bytes (multiple of 8), bit0 = used
 *   word1: offset of next free block, or HEAP_NIL (used blocks: 0)
 * The free list is kept sorted by offset so vPortFree can coalesce
 * with physical neighbours on both sides. */
#define HEAP_HDR_SIZE   8u
#define HEAP_NIL        0xFFFFFFFFu
#define HEAP_USED_BIT   1u
#define HEAP_MIN_SPLIT  16u

static uint32_t xFreeListHead = HEAP_NIL;
static uint32_t xHeapInited = 0u;

static uint32_t heap_word(uint32_t off) {
    return *(volatile uint32_t *)(ucHeap + off);
}

static void heap_set_word(uint32_t off, uint32_t v) {
    *(volatile uint32_t *)(ucHeap + off) = v;
}

static void heap_init_locked(void) {
    uint32_t total = ((uint32_t)configTOTAL_HEAP_SIZE) & ~7u;
    heap_set_word(0u, total);
    heap_set_word(4u, HEAP_NIL);
    xFreeListHead = 0u;
    xHeapInited = 1u;
}

void *pvPortMalloc(size_t xWantedSize) {
    uint8_t *p = NULL;
    uint32_t need = (uint32_t)(((xWantedSize + 7u) & ~(size_t)7u) +
                               HEAP_HDR_SIZE);
    portENTER_CRITICAL();
    if (xHeapInited == 0u) {
        heap_init_locked();
    }
    uint32_t prev = HEAP_NIL;
    uint32_t cur = xFreeListHead;
    while (cur != HEAP_NIL) {
        uint32_t blk = heap_word(cur);
        uint32_t bsize = blk & ~HEAP_USED_BIT;
        if (bsize >= need) {
            uint32_t next = heap_word(cur + 4u);
            if (bsize - need >= HEAP_MIN_SPLIT) {
                /* Split: used block at cur, remainder stays free. */
                uint32_t rem = cur + need;
                heap_set_word(rem, bsize - need);
                heap_set_word(rem + 4u, next);
                heap_set_word(cur, need | HEAP_USED_BIT);
                heap_set_word(cur + 4u, 0u);
                if (prev == HEAP_NIL) {
                    xFreeListHead = rem;
                } else {
                    heap_set_word(prev + 4u, rem);
                }
            } else {
                heap_set_word(cur, bsize | HEAP_USED_BIT);
                heap_set_word(cur + 4u, 0u);
                if (prev == HEAP_NIL) {
                    xFreeListHead = next;
                } else {
                    heap_set_word(prev + 4u, next);
                }
            }
            p = ucHeap + cur + HEAP_HDR_SIZE;
            break;
        }
        prev = cur;
        cur = heap_word(cur + 4u);
    }
    portEXIT_CRITICAL();
    return p;
}

void vPortFree(void *pv) {
    if (pv == NULL) return;
    uint32_t blk = (uint32_t)((uint8_t *)pv - ucHeap) - HEAP_HDR_SIZE;
    if (blk >= (uint32_t)configTOTAL_HEAP_SIZE) return;
    portENTER_CRITICAL();
    if (xHeapInited == 0u) {
        heap_init_locked();
    }
    uint32_t size = heap_word(blk) & ~HEAP_USED_BIT;
    heap_set_word(blk, size);
    /* Insert sorted by offset, coalescing with both neighbours. */
    uint32_t prev = HEAP_NIL;
    uint32_t cur = xFreeListHead;
    while (cur != HEAP_NIL && cur < blk) {
        prev = cur;
        cur = heap_word(cur + 4u);
    }
    if (cur != HEAP_NIL && blk + size == cur) {
        size += heap_word(cur) & ~HEAP_USED_BIT;
        heap_set_word(blk, size);
        cur = heap_word(cur + 4u);
    }
    heap_set_word(blk + 4u, cur);
    if (prev != HEAP_NIL) {
        uint32_t psize = heap_word(prev) & ~HEAP_USED_BIT;
        if (prev + psize == blk) {
            heap_set_word(prev, psize + size);
            heap_set_word(prev + 4u, cur);
        } else {
            heap_set_word(prev + 4u, blk);
        }
    } else {
        xFreeListHead = blk;
    }
    portEXIT_CRITICAL();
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
