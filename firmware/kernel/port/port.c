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
volatile uint32_t g_critical_underflow = 0u;   /* DIAG (audit P1-2) */
volatile uint32_t g_yield_in_critical = 0u;    /* DIAG (audit P1-2) */
extern volatile uint32_t g_tick_from_isr;      /* tasks.c */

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
        "mrs r12, SPSR\n"
        "str r12, [sp, #-8]!\n"       /* 2-word (8B) SPSR+pad slot below old sp: keeps 64B frame 8-byte aligned */
        "stmfd sp!, {r0-r12, lr}\n"
        "ldr r0, =pxCurrentTCB\n"
        "ldr r0, [r0]\n"
        "str sp, [r0]\n"
        "mrs r0, cpsr\n"
        "orr r0, r0, #0xC0\n"             /* mask I+F during switch (audit P1-4) */
        "msr cpsr_c, r0\n"
        "bl vTaskSwitchContext\n"
        "ldr r0, =pxCurrentTCB\n"
        "ldr r0, [r0]\n"
        "ldr sp, [r0]\n"
        "ldmfd sp!, {r0-r12, lr}\n"
        "ldr r12, [sp], #8\n"          /* pop SPSR+pad slot (resumed sp == yield sp) */
        "msr SPSR, r12\n"
        "movs pc, lr\n"
        ".ltorg\n"
        ".thumb\n"
        ::: "memory");
}

/* Task-return trap (audit P1-6): a task function must never return.
 * INIT frame carries entry in r12 and lr = trampoline; the trampoline
 * presets lr to this stub so a return lands here (counted + spin)
 * instead of silently restarting the task. */
volatile uint32_t g_task_returned = 0u;
__attribute__((used)) void vTaskExitStub(void) {   /* referenced only from trampoline asm: keep vs LTO */
    g_task_returned++;
    for (;;) {
        vTaskDelay(1000u);   /* 5 s at 200 Hz. NEVER a bare spin: the
                              * kernel is cooperative, a spinning task
                              * would starve every other task. */
    }
}

/* Thumb trampoline (must be Thumb: first-task entry arrives via
 * movs pc,lr with SPSR.T=1, so ARM code here would decode as garbage
 * — that was the 2026-12-08 bootloop). r12 = task entry (Thumb). */
__attribute__((naked, used)) static void vTaskTrampoline(void) {
    __asm__ volatile (
        "mov r12, r11\n"             /* entry in r11: SWI restore clobbers r12 with SPSR */
        "ldr r7, =vTaskExitStub\n"   /* Thumb literal load: lo regs only */
        "mov lr, r7\n"
        "bx r12\n"
        ".ltorg\n"
        ::: "memory");
}

/* ========================================================================
 *  Stack initialisation for a new task
 * ======================================================================== */

StackType_t *pxPortInitialiseStack(StackType_t *pxTopOfStack,
                                   TaskFunction_t pxTaskCode,
                                   void *pvParameters) {
    pxTopOfStack -= 2; *pxTopOfStack = (StackType_t)0x33u;     /* SPSR (+4B align pad above): 16-word (64B) frame */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)((uintptr_t)&vTaskTrampoline | 1u); /* lr = trampoline (returns -> exit stub) */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)0xDEADBEEFu;   /* r12 (SPSR scratch on restore; unused) */
    pxTopOfStack--; *pxTopOfStack = (StackType_t)((uintptr_t)pxTaskCode | 1u);   /* r11 = task entry (Thumb, trampoline source) */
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
    /* SPSR goes through r3, NOT r12: the INIT frame's r11 carries the
     * task entry for vTaskTrampoline. */
    __asm__ volatile (
        ".arm\n"
        "ldr r0, =pxCurrentTCB\n"
        "ldr r0, [r0]\n"
        "ldr sp, [r0]\n"
        "ldmfd sp!, {r0-r12, lr}\n"
        "ldr r3, [sp], #8\n"
        "msr SPSR, r3\n"
        "movs pc, lr\n"
        ".ltorg\n"
        ".thumb\n"
        ::: "memory");
}

/* ========================================================================
 *  Memory (simple static heap)
 * ======================================================================== */

static uint8_t ucHeap[ configTOTAL_HEAP_SIZE ] __attribute__((aligned(8)));

/* First-fit heap with free-list (replaces the old bump allocator
 * whose vPortFree leaked every block).
 * Block header (8 bytes inside ucHeap): word0 = total block size
 * (multiple of 8), bit0 = used; word1 = next free block offset
 * (HEAP_NIL at list end). Free list is UNSORTED (head-insert, no
 * coalescing): freed blocks are reused by first-fit search but
 * adjacent free blocks never merge. Acceptable for this kernel's
 * mostly long-lived allocations; fragmentation under churn is
 * the accepted trade-off.) */
#define HEAP_HDR_SIZE   8u
#define HEAP_NIL        0xFFFFFFFFu
#define HEAP_USED_BIT   1u
#define HEAP_MIN_SPLIT  16u
#define HEAP_W(off)     (*(volatile uint32_t *)(ucHeap + (off)))

static uint32_t xFreeListHead = HEAP_NIL;
static uint32_t xHeapInited = 0u;
#define HEAP_MAGIC  0xEA57F00Du   /* used-block word1 tag (audit P1-10) */
#ifndef RAM_SCHED_TEST
static uint32_t heap_free_bytes = 0u;
static uint32_t heap_min_free = 0u;
static uint32_t heap_allocs = 0u, heap_alloc_fails = 0u;
static uint32_t heap_frees = 0u, heap_invalid_frees = 0u;
#endif

static void heap_init_locked(void) {
    HEAP_W(0u) = ((uint32_t)configTOTAL_HEAP_SIZE) & ~7u;
    HEAP_W(4u) = HEAP_NIL;
    xFreeListHead = 0u;
    xHeapInited = 1u;
#ifndef RAM_SCHED_TEST
    heap_free_bytes = HEAP_W(0u);
    heap_min_free = heap_free_bytes;
#endif
}

void *pvPortMalloc(size_t xWantedSize) {
    uint8_t *p = NULL;
    if (xWantedSize > (size_t)configTOTAL_HEAP_SIZE) {
#ifndef RAM_SCHED_TEST
        portENTER_CRITICAL();
        if (xHeapInited == 0u) heap_init_locked();
        heap_alloc_fails++;
        portEXIT_CRITICAL();
#endif
        return NULL;
    }
    if (xWantedSize == 0u) xWantedSize = 1u; /* keep block >= HEAP_MIN_SPLIT (16B) */
    uint32_t need = (uint32_t)(((xWantedSize + 7u) & ~(size_t)7u) +
                               HEAP_HDR_SIZE);
    portENTER_CRITICAL();
    if (xHeapInited == 0u) heap_init_locked();
    uint32_t prev = HEAP_NIL;
    uint32_t cur = xFreeListHead;
    while (cur != HEAP_NIL) {
        uint32_t bsize = HEAP_W(cur) & ~HEAP_USED_BIT;
        uint32_t next = HEAP_W(cur + 4u);
        if (bsize >= need) {
            uint32_t give = cur;
            uint32_t rest = HEAP_NIL;
            if (bsize - need >= HEAP_MIN_SPLIT) {
                rest = cur + need;
                HEAP_W(rest) = bsize - need;
                HEAP_W(rest + 4u) = next;
                bsize = need;
            }
            HEAP_W(give) = bsize | HEAP_USED_BIT;
            HEAP_W(give + 4u) = HEAP_MAGIC;
#ifndef RAM_SCHED_TEST
            heap_allocs++;
            heap_free_bytes -= bsize;
            if (heap_free_bytes < heap_min_free) heap_min_free = heap_free_bytes;
#endif
            if (prev == HEAP_NIL) {
                xFreeListHead = (rest != HEAP_NIL) ? rest : next;
            } else {
                HEAP_W(prev + 4u) = (rest != HEAP_NIL) ? rest : next;
            }
            p = ucHeap + give + HEAP_HDR_SIZE;
            break;
        }
        prev = cur;
        cur = next;
    }
#ifndef RAM_SCHED_TEST
    if (p == NULL) heap_alloc_fails++;
#endif
    portEXIT_CRITICAL();
    return p;
}

void vPortFree(void *pv) {
    if (pv == NULL) return;
    uint32_t blk = (uint32_t)((uint8_t *)pv - ucHeap) - HEAP_HDR_SIZE;
    if (blk >= (uint32_t)configTOTAL_HEAP_SIZE || (blk & 7u) != 0u) {
#ifndef RAM_SCHED_TEST
        portENTER_CRITICAL();
        if (xHeapInited == 0u) heap_init_locked();
        heap_invalid_frees++;
        portEXIT_CRITICAL();
#endif
        return;
    }
    portENTER_CRITICAL();
    if (xHeapInited == 0u) heap_init_locked();
    if ((HEAP_W(blk) & HEAP_USED_BIT) == 0u) {
#ifndef RAM_SCHED_TEST
        heap_invalid_frees++;   /* double free */
#endif
        portEXIT_CRITICAL();
        return;
    }
#ifndef RAM_SCHED_TEST
    if (HEAP_W(blk + 4u) != HEAP_MAGIC) {
        heap_invalid_frees++;   /* interior/foreign pointer (audit P1-10) */
        portEXIT_CRITICAL();
        return;
    }
#endif
    uint32_t bsize = HEAP_W(blk) & ~HEAP_USED_BIT;
#ifndef RAM_SCHED_TEST
    heap_frees++;
    heap_free_bytes += bsize;
#endif
    HEAP_W(blk) = bsize;
    /* Address-sorted insertion + immediate coalescing with neighbors */
    uint32_t prev = HEAP_NIL;
    uint32_t cur = xFreeListHead;
    while (cur != HEAP_NIL && cur < blk) {
        prev = cur;
        cur = HEAP_W(cur + 4u);
    }
    HEAP_W(blk + 4u) = cur;
    if (cur != HEAP_NIL && (blk + bsize) == cur) {
        bsize += HEAP_W(cur) & ~HEAP_USED_BIT;
        HEAP_W(blk) = bsize;
        HEAP_W(blk + 4u) = HEAP_W(cur + 4u);
    }
    if (prev == HEAP_NIL) {
        xFreeListHead = blk;
    } else {
        uint32_t psize = HEAP_W(prev) & ~HEAP_USED_BIT;
        if ((prev + psize) == blk) {
            HEAP_W(prev) = psize + bsize;
            HEAP_W(prev + 4u) = HEAP_W(blk + 4u);
        } else {
            HEAP_W(prev + 4u) = blk;
        }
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
    /* GPT1 IRQ is acknowledged by the caller (GPT_STA read).
     * The ISR is the PRIMARY tick source (audit P0.3: previously it
     * never incremented, so ticks only advanced when every task was
     * delayed). vTaskSwitchContext keeps a GPT4-poll fallback that
     * is guarded against double-counting if GPT1 delivery fails. */
    (void)xTaskIncrementTick();
#ifndef RAM_SCHED_TEST
    g_tick_from_isr++;
#endif
}

/* Install SWI handler address in vector table at 0x28.
 * Handler body is ARM code in a Thumb-compiled TU, so its symbol is odd;
 * clear bit0 so LDR PC enters ARM state, not Thumb. */
void vPortInstallSWIHandler(void) {
    /* volatile + opaque address: plain store through (void*)0 is
     * null-deref UB and GCC deletes it even when volatile (same bug
     * as hal/irq.c vector copy — see there for the full story). */
    uint32_t vec_addr = 0u;
    __asm__ volatile("" : "+r"(vec_addr));
    volatile uint32_t *vt = (volatile uint32_t *)(uintptr_t)vec_addr;
    vt[10] = (uint32_t)vPortSWIHandler & ~1u;
}

#ifndef RAM_SCHED_TEST
/* Heap statistics for diagnostics (audit §8). Walks under critical. */
void portHeapStats(heap_stats_t *out) {
    if (out == NULL) return;
    portENTER_CRITICAL();
    if (xHeapInited == 0u) heap_init_locked();
    out->total = (uint32_t)configTOTAL_HEAP_SIZE;
    out->free_bytes = heap_free_bytes;
    out->used_bytes = (uint32_t)configTOTAL_HEAP_SIZE - heap_free_bytes;
    out->min_free_ever = heap_min_free;
    out->allocs = heap_allocs;
    out->alloc_fails = heap_alloc_fails;
    out->frees = heap_frees;
    out->invalid_frees = heap_invalid_frees;
    uint32_t largest = 0u;
    uint32_t cur = xFreeListHead;
    while (cur != HEAP_NIL) {
        uint32_t bsize = HEAP_W(cur) & ~HEAP_USED_BIT;
        if (bsize > largest) largest = bsize;
        cur = HEAP_W(cur + 4u);
    }
    out->largest_free = largest;
    portEXIT_CRITICAL();
}

uint32_t portHeapWalkOk(void) {
    uint32_t total = ((uint32_t)configTOTAL_HEAP_SIZE) & ~7u;
    uint32_t off = 0u;
    int ok = 1;
    portENTER_CRITICAL();
    if (xHeapInited == 0u) heap_init_locked();
    while (off < total) {
        uint32_t bsize = HEAP_W(off) & ~HEAP_USED_BIT;
        if (bsize < 16u || (off + bsize) > total) { ok = 0; break; }
        off += bsize;
    }
    if (off != total) ok = 0;
    portEXIT_CRITICAL();
    return ok ? 1u : 0u;
}
#endif /* RAM_SCHED_TEST */
