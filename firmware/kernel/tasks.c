#include "FreeRTOS.h"
#include "task.h"
#include "list.h"
#include "portmacro.h"
#include "semphr.h"
#include "queue.h"
#include "hal/mt6261.h"

/* ========================================================================
 *  Task scheduler (ARM7EJ-S port)
 * ======================================================================== */

/* Current TCB */
volatile tskTCB *volatile pxCurrentTCB = NULL;

/* Delayed task lists */
static List_t xDelayedTaskList1;
static List_t xDelayedTaskList2;
static List_t *pxDelayedTaskList = &xDelayedTaskList1;
#ifndef RAM_SCHED_TEST
static tskTCB *apxRegistry[8];
static uint8_t ucRegistryCount = 0u;   /* append-only diag registry (audit §8) */
typedef struct {
    uint32_t magic;
    uint32_t tick;
    uint32_t gpt4;
    uint32_t trips;
    tskTCB *tcb;
} wd_health_rec_t;
static wd_health_rec_t wd_health __attribute__((section(".noinit"), used));
#endif

/* Ready task lists - one per priority */
static List_t xReadyTasksList[ configMAX_PRIORITIES ];
static volatile UBaseType_t uxTopReadyPriority = 0u;

/* Tick count */
volatile TickType_t xTickCount = 0u;   /* non-static: fault_save (start.S) reads it */

/* Scheduler state */
volatile BaseType_t xSchedulerRunning = pdFALSE;

extern void *pvPortMalloc(size_t xWantedSize);
extern void vPortFree(void *pv);

/* ========================================================================
 *  Task switching
 * ======================================================================== */

/* Task switching (called from SWI handler in port.c) */
volatile uint32_t g_spin_polls = 0u;   /* DIAG: all-delayed spin fallback checks */
#ifndef RAM_SCHED_TEST
volatile uint32_t g_tick_from_spin = 0u;   /* DIAG: ticks advanced by GPT4 fallback (audit P0-1) */
#endif
volatile uint32_t g_tick_from_isr = 0u;    /* DIAG: ticks advanced by GPT1 ISR (port.c) */
extern volatile uint32_t g_switches;   /* DIAG (main.c) */
__attribute__((used)) void vTaskSwitchContext(void) {
    UBaseType_t uxPrio;
    g_switches++;
    List_t *pxList;
    ListItem_t *pxItem;

    /* DIAG: outgoing-task stack canary (breach = fast KPLED strobe) */
    if (pxCurrentTCB != NULL && pxCurrentTCB != ((tskTCB *)(void *)0)) {
        StackType_t *st = pxCurrentTCB->pxStack;
        if (st != NULL && (st[0] != (StackType_t)0xA5A5A5A5u ||
                           st[1] != (StackType_t)0xA5A5A5A5u ||
                           st[2] != (StackType_t)0xA5A5A5A5u ||
                           st[3] != (StackType_t)0xA5A5A5A5u)) {
            extern void delay_ms(uint32_t ms);
            for (;;) {
                PMU_KPLED_CON0 = 3u;
                delay_ms(60u);
                PMU_KPLED_CON0 = 0u;
                delay_ms(60u);
            }
        }
    }

    uint32_t ulLastTickPoll = GPT4_DAT;
    uint32_t ulTickAtPoll = xTickCount;
    for (;;) {
        for (uxPrio = configMAX_PRIORITIES; uxPrio > 0u; uxPrio--) {
            if (xReadyTasksList[uxPrio - 1u].uxNumberOfItems > 0u) {
                uxTopReadyPriority = uxPrio - 1u;
                break;
            }
        }
        if (uxPrio > 0u) {
            break;
        }
        {
            extern volatile uint32_t g_spin_polls;     /* DIAG */
            portEnableInterrupts();
            uint32_t now = GPT4_DAT;
            if ((uint32_t)(now - ulLastTickPoll) >= 6u * GPT4_TICKS_MS) {
                ulLastTickPoll = now;
                g_spin_polls++;
                uint32_t saved = portSetInterruptMask();
                if (xTickCount == ulTickAtPoll) {
                    (void)xTaskIncrementTick();
#ifndef RAM_SCHED_TEST
                    g_tick_from_spin++;
#endif
                }
                ulTickAtPoll = xTickCount;
                portClearInterruptMask(saved);
            }
        }
    }
    (void)portSetInterruptMask();   /* final pick atomic vs tick ISR */

    pxList = &xReadyTasksList[uxTopReadyPriority];
    pxItem = pxList->pxIndex->pxNext;   /* round-robin within priority */
    if (pxItem == &pxList->xListEnd) {
        pxItem = pxItem->pxNext;
    }
    /* DIAG: list integrity (bad pick = slow KPLED blink) */
    if (pxItem == &pxList->xListEnd || pxItem->pvOwner == NULL ||
        pxItem->pvContainer != (void *)pxList) {
        extern void delay_ms(uint32_t ms);
        for (;;) {
            PMU_KPLED_CON0 = 3u;
            delay_ms(800u);
            PMU_KPLED_CON0 = 0u;
            delay_ms(800u);
        }
    }
    pxList->pxIndex = pxItem;

    pxCurrentTCB = (tskTCB *)pxItem->pvOwner;
#ifndef RAM_SCHED_TEST
    pxCurrentTCB->ulRunCount++;
    if (pxCurrentTCB->xLastWakeTick != 0u) {
        int32_t late = (int32_t)(xTickCount - pxCurrentTCB->xLastWakeTick);
        if (late > 0 && (uint32_t)late > pxCurrentTCB->ulMaxWakeLateness) {
            pxCurrentTCB->ulMaxWakeLateness = (uint32_t)late;
        }
        pxCurrentTCB->xLastWakeTick = 0u;
    }
#endif
}

/* ========================================================================
 *  List insert helper
 * ======================================================================== */

/* Insert before pxIndex (standard FreeRTOS tail insert for round-robin / FIFO) */
void vListInsertEnd(List_t *pxList, ListItem_t *pxNewListItem) {
    ListItem_t *pxIndex = pxList->pxIndex;
    pxNewListItem->pxNext = pxIndex;
    pxNewListItem->pxPrevious = pxIndex->pxPrevious;
    pxIndex->pxPrevious->pxNext = pxNewListItem;
    pxIndex->pxPrevious = pxNewListItem;
    pxNewListItem->pvContainer = pxList;
    pxList->uxNumberOfItems++;
}

/* Remove an item from its containing list, fixing the list index if it
 * pointed at the removed item.  Without this, pxIndex dangles into the
 * delayed list and the next insert creates a self-loop (see audit Bug 3). */
static UBaseType_t uxListRemove(ListItem_t *pxItemToRemove) {
    List_t *pxList = (List_t *)pxItemToRemove->pvContainer;
    pxItemToRemove->pxNext->pxPrevious = pxItemToRemove->pxPrevious;
    pxItemToRemove->pxPrevious->pxNext = pxItemToRemove->pxNext;
    if (pxList->pxIndex == pxItemToRemove) {
        pxList->pxIndex = pxItemToRemove->pxPrevious;
    }
    pxItemToRemove->pvContainer = NULL;
    return --pxList->uxNumberOfItems;
}

/* ========================================================================
 *  Task creation
 * ======================================================================== */

extern StackType_t *pxPortInitialiseStack(StackType_t *pxTopOfStack,
                                          TaskFunction_t pxTaskCode,
                                          void *pvParameters);

BaseType_t xTaskCreate(TaskFunction_t pxTaskCode,
                       const char *const pcName,
                       uint16_t usStackDepth,
                       void *pvParameters,
                       UBaseType_t uxPriority,
                       TaskHandle_t *pxCreatedTask) {
    if (pxTaskCode == NULL || pcName == NULL) {
        return pdFAIL;
    }
    if (uxPriority >= configMAX_PRIORITIES) {
        uxPriority = configMAX_PRIORITIES - 1u;
    }
    if (usStackDepth < 24u) {
        return pdFAIL;   /* pxPortInitialiseStack frame needs >= 15 words + margin */
    }

    StackType_t *pxStack = (StackType_t *)pvPortMalloc(usStackDepth * sizeof(StackType_t));
    if (pxStack == NULL) {
        return pdFAIL;
    }
#ifndef RAM_SCHED_TEST
    /* Full-stack 0xA5 pattern: bottom 4 words remain the switch-away
     * canary; the rest enables high-water-mark scans (audit §8). */
    for (uint32_t wi = 0u; wi < usStackDepth; wi++) {
        pxStack[wi] = (StackType_t)0xA5A5A5A5u;
    }
#else
    pxStack[0] = (StackType_t)0xA5A5A5A5u;
    pxStack[1] = (StackType_t)0xA5A5A5A5u;
    pxStack[2] = (StackType_t)0xA5A5A5A5u;
    pxStack[3] = (StackType_t)0xA5A5A5A5u;
#endif

    tskTCB *pxNewTCB = (tskTCB *)pvPortMalloc(sizeof(tskTCB));
    if (pxNewTCB == NULL) {
        vPortFree(pxStack);
        return pdFAIL;
    }

    pxNewTCB->uxPriority = uxPriority;
    pxNewTCB->pxStack = pxStack;
    pxNewTCB->pxTopOfStack = pxPortInitialiseStack(pxStack + usStackDepth,
                                                    pxTaskCode, pvParameters);
    pxNewTCB->ulNotifiedValue = 0u;
    pxNewTCB->ucNotifyState = 0u;
#ifndef RAM_SCHED_TEST
    pxNewTCB->usStackDepth = usStackDepth;
    pxNewTCB->usStackHWMWords = usStackDepth;
    pxNewTCB->ulRunCount = 0u;
    pxNewTCB->ulLastLoopGPT4 = 0u;
    pxNewTCB->ulLoopStartGPT4 = 0u;
    pxNewTCB->ulMaxLoopPeriodGPT4 = 0u;
    pxNewTCB->ulMaxExecGPT4 = 0u;
    pxNewTCB->ulOverrunCount = 0u;
    pxNewTCB->ulLoopBudgetGPT4 = 0u;
    pxNewTCB->ulDelayCount = 0u;
    pxNewTCB->ulMaxWakeLateness = 0u;
    pxNewTCB->xLastWakeTick = 0u;
#endif
    portENTER_CRITICAL();
#ifndef RAM_SCHED_TEST
    if (ucRegistryCount < 8u) {
        apxRegistry[ucRegistryCount++] = pxNewTCB;
    }
#endif

    uint8_t i;
    for (i = 0u; i < (configMAX_TASK_NAME_LEN - 1u) && pcName[i] != '\0'; i++) {
        pxNewTCB->pcTaskName[i] = pcName[i];
    }
    pxNewTCB->pcTaskName[i] = '\0';

    vListInitialiseItem(&pxNewTCB->xStateListItem);
    vListInitialiseItem(&pxNewTCB->xEventListItem);
    pxNewTCB->xStateListItem.pvOwner = pxNewTCB;
    pxNewTCB->xStateListItem.xItemValue = (TickType_t)uxPriority;
    pxNewTCB->xEventListItem.pvOwner = pxNewTCB;

    vListInsertEnd(&xReadyTasksList[uxPriority], &pxNewTCB->xStateListItem);
    portEXIT_CRITICAL();

    if (pxCreatedTask != NULL) {
        *pxCreatedTask = (TaskHandle_t)pxNewTCB;
    }

    return pdPASS;
}

void vTaskDelete(TaskHandle_t pxTaskToDelete) {
    (void)pxTaskToDelete;
}

/* ========================================================================
 *  Scheduler start/end
 * ======================================================================== */

void vTaskStartScheduler(void) {
    if (xSchedulerRunning == pdFALSE) {
        uxTopReadyPriority = 0u;
        for (UBaseType_t uxPrio = configMAX_PRIORITIES; uxPrio > 0u; uxPrio--) {
            if (xReadyTasksList[uxPrio - 1u].uxNumberOfItems > 0u) {
                uxTopReadyPriority = uxPrio - 1u;
                break;
            }
        }

        List_t *pxList = &xReadyTasksList[uxTopReadyPriority];
        ListItem_t *pxItem;
        if (pxList->uxNumberOfItems == 0u) {
            return;   /* no task to start; caller falls back */
        }
        pxItem = pxList->pxIndex->pxNext;
        if (pxItem == &pxList->xListEnd) {
            pxItem = pxItem->pxNext;
        }
        pxList->pxIndex = pxItem;
        pxCurrentTCB = (tskTCB *)pxItem->pvOwner;

        xSchedulerRunning = pdTRUE;

        extern void vPortInstallSWIHandler(void);
        vPortInstallSWIHandler();

        extern void vPortStartFirstTask(void);
        /* Body is ARM asm in a Thumb TU (symbol is odd); call even addr. */
        ((void (*)(void))((uint32_t)vPortStartFirstTask & ~1u))();

        for (;;);
    }
}

void vTaskEndScheduler(void) {
    xSchedulerRunning = pdFALSE;
}

/* ========================================================================
 *  Tick
 * ======================================================================== */

TickType_t xTaskGetTickCount(void) {
    TickType_t xTicks;
    portENTER_CRITICAL();
    xTicks = xTickCount;
    portEXIT_CRITICAL();
    return xTicks;
}

BaseType_t xTaskIncrementTick(void) {
    BaseType_t xSwitchRequired = pdFALSE;
    xTickCount++;
#ifndef RAM_SCHED_TEST
    /* Per-task watchdog (record-only) + freeze auto-reboot: trip if
     * loop-mark age exceeds budget*1.5. Checked here (200 Hz ISR +
     * spin fallback both call this). Latches per episode;
     * TASK_LOOP_BEGIN clears on progress. */
    {
        uint32_t now = GPT4_DAT;
        uint32_t min_age = 0xFFFFFFFFu;
        for (uint8_t wi = 0u; wi < ucRegistryCount; wi++) {
            tskTCB *t = apxRegistry[wi];
            if (t->ulLastLoopGPT4 == 0u) continue; /* never ran yet */
            uint32_t age = (uint32_t)(now - t->ulLastLoopGPT4);
            if (age < min_age) min_age = age;
            if (t->ulLoopBudgetGPT4 != 0u && t->ulWDTripped == 0u) {
                if (age > t->ulLoopBudgetGPT4 + (t->ulLoopBudgetGPT4 / 2u)) {
                    t->ulWDTripped = 1u;
                    t->ulWDTripCount++;
                    wd_health.magic = 0x57444348u;   /* WDH */
                    wd_health.tick = xTickCount;
                    wd_health.gpt4 = now;
                    wd_health.trips++;
                    wd_health.tcb = t;
                }
            }
        }
        /* Freeze auto-reboot: the scheduler is cooperative, so one
         * spinning or deadlocked task starves every other task and no
         * loop mark moves - but this ISR still runs (IRQs on), so the
         * reset is issued from here. 20 s is well above the longest
         * legitimate non-yielding operation (largest budget is 15 s).
         * IRQ-off hangs are not covered (ISR cannot run); the update
         * path kicks the HW WDT itself instead. */
        if (min_age != 0xFFFFFFFFu && min_age > (20000u * GPT4_TICKS_MS)) {
            WDT_SWRST = WDT_SWRST_KEY;
        }
    }
#endif

    List_t *pxList = pxDelayedTaskList;
    ListItem_t *pxItem = pxList->xListEnd.pxNext;
    while (pxItem != &pxList->xListEnd) {
        if ((int32_t)(xTickCount - pxItem->xItemValue) >= 0) {   /* signed: wrap-safe (audit P1-1) */
            tskTCB *pxTCB = (tskTCB *)pxItem->pvOwner;
            ListItem_t *pxNextItem = pxItem->pxNext;
            (void)uxListRemove(&pxTCB->xStateListItem);
            pxItem = pxNextItem;
            vListInsertEnd(&xReadyTasksList[pxTCB->uxPriority], &pxTCB->xStateListItem);
            xSwitchRequired = pdTRUE;
        } else {
            pxItem = pxItem->pxNext;
        }
    }

    return xSwitchRequired;
}

void vTaskDelay(TickType_t xTicksToDelay) {
    if (pxCurrentTCB == NULL) return;   /* pre-scheduler call guard (audit P1-5) */
    if (xTicksToDelay > 0u) {
        /* Critical section over the list surgery: the GPT tick ISR
         * (xTaskIncrementTick) iterates the delayed list; without
         * masking it can run between remove and insert and lose
         * this task forever (HW freeze after a few seconds). */
        portENTER_CRITICAL();
        TickType_t xWakeTime = xTickCount + xTicksToDelay;

        (void)uxListRemove((ListItem_t *)&pxCurrentTCB->xStateListItem);

        pxCurrentTCB->xStateListItem.xItemValue = xWakeTime;
#ifndef RAM_SCHED_TEST
        pxCurrentTCB->ulDelayCount++;
        pxCurrentTCB->xLastWakeTick = xWakeTime;
#endif
        vListInsertEnd(pxDelayedTaskList, (ListItem_t *)&pxCurrentTCB->xStateListItem);
        portEXIT_CRITICAL();

        portYIELD();
    }
}

/* ========================================================================
 *  List initialisation (called at boot)
 * ======================================================================== */

void vTaskListsInitialise(void) {
    for (UBaseType_t i = 0u; i < configMAX_PRIORITIES; i++) {
        vListInitialise(&xReadyTasksList[i]);
    }
    vListInitialise(&xDelayedTaskList1);
    vListInitialise(&xDelayedTaskList2);
}

/* ========================================================================
 *  Diagnostics snapshot (audit §8): registry walk under critical
 *  section; caller prints after the copy (no printing under mask).
 * ======================================================================== */

#ifndef RAM_SCHED_TEST
uint32_t kernel_task_snapshot(kernel_task_info_t *out, uint32_t max) {
    uint32_t count = 0u;
    if (out == NULL || max == 0u) {
        return 0u;
    }
    portENTER_CRITICAL();
    for (uint8_t i = 0u; i < ucRegistryCount && count < max; i++) {
        tskTCB *t = apxRegistry[i];
        kernel_task_info_t *inf = &out[count++];
        uint8_t ni = 0u;
        while (ni + 1u < configMAX_TASK_NAME_LEN && t->pcTaskName[ni] != '\0') {
            inf->pcName[ni] = t->pcTaskName[ni];
            ni++;
        }
        inf->pcName[ni] = '\0';
        inf->uxPriority = t->uxPriority;
        inf->pxStack = t->pxStack;
        inf->pxTopOfStack = (StackType_t *)t->pxTopOfStack;
        inf->usStackDepth = t->usStackDepth;
        inf->ulRunCount = t->ulRunCount;
        inf->ulMaxLoopPeriodGPT4 = t->ulMaxLoopPeriodGPT4;
        inf->ulMaxExecGPT4 = t->ulMaxExecGPT4;
        inf->ulOverrunCount = t->ulOverrunCount;
        inf->ulDelayCount = t->ulDelayCount;
        inf->ulMaxWakeLateness = t->ulMaxWakeLateness;
        inf->ulWDTripCount = t->ulWDTripCount;
        /* state: running / delayed (in delayed list) / ready */
        inf->state = KTS_READY;
        inf->xWakeTick = 0u;
        if ((tskTCB *)pxCurrentTCB == t) {
            inf->state = KTS_RUNNING;
        } else {
            ListItem_t *it = pxDelayedTaskList->xListEnd.pxNext;
            while (it != &pxDelayedTaskList->xListEnd) {
                if (it->pvOwner == (void *)t) {
                    inf->state = KTS_BLOCKED;
                    inf->xWakeTick = it->xItemValue;
                    break;
                }
                it = it->pxNext;
            }
        }
        /* HWM: free words = leading 0xA5 pattern words from base */
        uint32_t free_words = 0u;
        while (free_words < t->usStackDepth &&
               t->pxStack[free_words] == (StackType_t)0xA5A5A5A5u) {
            free_words++;
        }
        inf->usStackHWMWords = (uint16_t)free_words;
        t->usStackHWMWords = inf->usStackHWMWords;
    }
    portEXIT_CRITICAL();
    return count;
}

void xTaskSetLoopBudgetByName(const char *pcName, uint32_t ulBudgetGPT4Ticks) {
    if (pcName == NULL) return;
    for (uint8_t i = 0u; i < ucRegistryCount; i++) {
        tskTCB *t = apxRegistry[i];
        uint8_t j = 0u;
        int match = 1;
        while (pcName[j] != '\0' || t->pcTaskName[j] != '\0') {
            if (pcName[j] != t->pcTaskName[j]) { match = 0; break; }
            j++;
        }
        if (match) {
            t->ulLoopBudgetGPT4 = ulBudgetGPT4Ticks;
            return;
        }
    }
}

#endif /* RAM_SCHED_TEST (snapshot/budget are FLASH diag-only) */

#ifndef RAM_SCHED_TEST
void vTaskDelayUntil(TickType_t *pxPrevWakeTime, TickType_t xPeriodTicks) {
    if (pxPrevWakeTime == NULL || xPeriodTicks == 0u || pxCurrentTCB == NULL) {
        return;
    }
    portENTER_CRITICAL();
    TickType_t xWakeTime = *pxPrevWakeTime + xPeriodTicks;
    if ((int32_t)(xWakeTime - xTickCount) > 0) {
        (void)uxListRemove((ListItem_t *)&pxCurrentTCB->xStateListItem);
        pxCurrentTCB->xStateListItem.xItemValue = xWakeTime;
        pxCurrentTCB->ulDelayCount++;
        pxCurrentTCB->xLastWakeTick = xWakeTime;
        vListInsertEnd(pxDelayedTaskList, (ListItem_t *)&pxCurrentTCB->xStateListItem);
        *pxPrevWakeTime = xWakeTime;
        portEXIT_CRITICAL();
        portYIELD();
    } else {
        *pxPrevWakeTime = xTickCount;   /* overdue: resync and yield so lower-prio tasks cannot starve */
        portEXIT_CRITICAL();
        portYIELD();
    }
}
#endif /* !RAM_SCHED_TEST */

/* ========================================================================
 *  Watchdog health getters (record-only phase; HW WDT not yet armed
 *  by the kernel — measurement via `wdtarm` console command first).
 * ======================================================================== */

#ifndef RAM_SCHED_TEST
uint32_t kernel_watchdog_trips(void) {
    if (wd_health.magic != 0x57444348u) return 0u;
    return wd_health.trips;
}

uint32_t kernel_watchdog_health(uint32_t *out_tick, uint32_t *out_gpt4, uint32_t *out_tcb) {
    if (wd_health.magic != 0x57444348u) return 0u;
    if (out_tick) *out_tick = wd_health.tick;
    if (out_gpt4) *out_gpt4 = wd_health.gpt4;
    if (out_tcb) *out_tcb = (uint32_t)(uintptr_t)wd_health.tcb;
    return wd_health.trips;
}

/* True while any task is latched as wedged (loop-mark age over
 * budget*1.5). The latch clears on that task's next TASK_LOOP_BEGIN, so
 * a slow but progressing task stops reporting wedged as soon as it
 * moves again. The heartbeat task gates the WDT kick on this. */
uint8_t kernel_watchdog_wedged(void) {
    for (uint8_t i = 0u; i < ucRegistryCount; i++) {
        if (apxRegistry[i]->ulWDTripped != 0u) return 1u;
    }
    return 0u;
}
#endif

#ifndef RAM_SCHED_TEST
/* ========================================================================
 *  Binary semaphore + queue (minimal blocking implementations).
 *  Blocking pattern: xEventListItem joins the wait list, xStateListItem
 *  joins the delayed list with the deadline; wake-by-give removes the
 *  event item (pvContainer==NULL marks "woken"), timeout leaves it
 *  listed for the woken task to unlink. All list surgery under
 *  portENTER_CRITICAL (tick ISR does the same kind of surgery).
 * ======================================================================== */

typedef struct {
    List_t xWaitList;
    uint32_t uxCount;
} sem_cb_t;

typedef struct {
    List_t xRecvWait;
    List_t xSendWait;
    uint8_t *pucBuffer;
    uint32_t uxCapacity;
    uint32_t uxItemSize;
    uint32_t uxCount;
    uint32_t uxHead;
    uint32_t uxTail;
} queue_cb_t;

static void sem_list_init(List_t *pxList) {
    vListInitialise(pxList);   /* sets End marker links + xItemValue */
    pxList->xListEnd.pvOwner = NULL;
    pxList->xListEnd.pvContainer = pxList;
}

static TickType_t sem_wake_tick(TickType_t xTimeout) {
    if (xTimeout > 0x7FFFFFFFu) {
        xTimeout = 0x7FFFFFFFu;
    }
    return xTickCount + xTimeout;
}

/* Caller MUST already hold portENTER_CRITICAL(); exits critical and yields. */
static void sem_block_current_locked(List_t *pxWaitList, TickType_t xWakeTick) {
    vListInsertEnd(pxWaitList, (ListItem_t *)&pxCurrentTCB->xEventListItem);
    (void)uxListRemove((ListItem_t *)&pxCurrentTCB->xStateListItem);
    pxCurrentTCB->xStateListItem.xItemValue = xWakeTick;
    vListInsertEnd(pxDelayedTaskList, (ListItem_t *)&pxCurrentTCB->xStateListItem);
    portEXIT_CRITICAL();
    portYIELD();
}

/* Wake the longest-waiting (FIFO) task on a list. Caller holds
 * critical. vListInsertEnd inserts before pxIndex (xListEnd), so
 * End->pxNext is the FIRST inserted (oldest waiter). */
static BaseType_t sem_wake_one(List_t *pxWaitList, BaseType_t *pxHigherPrioWoken) {
    ListItem_t *pxItem = pxWaitList->xListEnd.pxNext;
    while (pxItem != &pxWaitList->xListEnd) {
        tskTCB *pxWoken = (tskTCB *)pxItem->pvOwner;
        ListItem_t *pxNext = pxItem->pxNext;
        if (pxWoken->xStateListItem.pvContainer == (void *)pxDelayedTaskList) {
            (void)uxListRemove(pxItem);
            (void)uxListRemove(&pxWoken->xStateListItem);
            vListInsertEnd(&xReadyTasksList[pxWoken->uxPriority], &pxWoken->xStateListItem);
            if (pxHigherPrioWoken != NULL && pxCurrentTCB != NULL &&
                pxWoken->uxPriority > pxCurrentTCB->uxPriority) {
                *pxHigherPrioWoken = pdTRUE;
            }
            return pdTRUE;
        }
        pxItem = pxNext;
    }
    return pdFALSE;
}

/* After a blocking return: unlink our event item if still listed
 * (timeout path). Returns pdTRUE if woken by give/send/recv. */
static BaseType_t sem_block_result(List_t *pxWaitList) {
    BaseType_t xWoken;
    (void)pxWaitList;
    portENTER_CRITICAL();
    if (pxCurrentTCB->xEventListItem.pvContainer != NULL) {
        (void)uxListRemove((ListItem_t *)&pxCurrentTCB->xEventListItem);
        xWoken = pdFALSE;   /* timeout */
    } else {
        xWoken = pdTRUE;    /* woken by peer */
    }
    portEXIT_CRITICAL();
    return xWoken;
}

static void sem_copy_bytes(uint8_t *dst, const uint8_t *src, uint32_t n) {
    for (uint32_t i = 0u; i < n; i++) {
        dst[i] = src[i];
    }
}

/* ---- binary semaphore ---- */

SemaphoreHandle_t xSemaphoreCreateBinary(void) {
    sem_cb_t *pxSem = (sem_cb_t *)pvPortMalloc(sizeof(sem_cb_t));
    if (pxSem == NULL) {
        return NULL;
    }
    sem_list_init(&pxSem->xWaitList);
    pxSem->uxCount = 0u;
    return (SemaphoreHandle_t)pxSem;
}

BaseType_t xSemaphoreTake(SemaphoreHandle_t xSemaphore, TickType_t xTicksToWait) {
    sem_cb_t *pxSem = (sem_cb_t *)xSemaphore;
    if (pxSem == NULL || pxCurrentTCB == NULL) return pdFALSE;
    TickType_t xDeadline = sem_wake_tick(xTicksToWait);
    for (;;) {
        portENTER_CRITICAL();
        if (pxSem->uxCount > 0u) {
            pxSem->uxCount--;
            portEXIT_CRITICAL();
            return pdTRUE;
        }
        if (xTicksToWait == 0u ||
            (int32_t)(xTickCount - xDeadline) >= 0) {
            portEXIT_CRITICAL();
            return pdFALSE;
        }
        sem_block_current_locked(&pxSem->xWaitList, xDeadline);
        if (sem_block_result(&pxSem->xWaitList) == pdFALSE) {
            return pdFALSE;   /* timeout */
        }
        /* Woken by Give: token transferred directly (count stays 0). */
        return pdTRUE;
    }
}

static BaseType_t sem_give_impl(SemaphoreHandle_t xSemaphore, BaseType_t *pxHigherPrioWoken) {
    sem_cb_t *pxSem = (sem_cb_t *)xSemaphore;
    if (pxSem == NULL) return pdFALSE;
    portENTER_CRITICAL();
    if (sem_wake_one(&pxSem->xWaitList, pxHigherPrioWoken) == pdTRUE) {
        portEXIT_CRITICAL();
        return pdTRUE;
    }
    if (pxSem->uxCount >= 1u) {
        portEXIT_CRITICAL();
        return pdFALSE;   /* already full */
    }
    pxSem->uxCount = 1u;
    portEXIT_CRITICAL();
    return pdTRUE;
}

BaseType_t xSemaphoreGive(SemaphoreHandle_t xSemaphore) {
    return sem_give_impl(xSemaphore, NULL);
}

BaseType_t xSemaphoreGiveFromISR(SemaphoreHandle_t xSemaphore, BaseType_t *pxHigherPriorityTaskWoken) {
    BaseType_t xHigher = pdFALSE;
    BaseType_t xRes = sem_give_impl(xSemaphore, &xHigher);
    if (pxHigherPriorityTaskWoken != NULL) {
        *pxHigherPriorityTaskWoken = xHigher;
    }
    return xRes;
}

/* ---- queue ---- */

QueueHandle_t xQueueCreate(uint32_t uxQueueLength, uint32_t ulItemSize) {
    if (uxQueueLength == 0u || ulItemSize == 0u ||
        uxQueueLength > (0xFFFFFFFFu / ulItemSize)) return NULL;
    queue_cb_t *pxQ = (queue_cb_t *)pvPortMalloc(sizeof(queue_cb_t));
    if (pxQ == NULL) return NULL;
    pxQ->pucBuffer = (uint8_t *)pvPortMalloc(uxQueueLength * ulItemSize);
    if (pxQ->pucBuffer == NULL) {
        vPortFree(pxQ);
        return NULL;
    }
    sem_list_init(&pxQ->xRecvWait);
    sem_list_init(&pxQ->xSendWait);
    pxQ->uxCapacity = uxQueueLength;
    pxQ->uxItemSize = ulItemSize;
    pxQ->uxCount = 0u;
    pxQ->uxHead = 0u;
    pxQ->uxTail = 0u;
    return (QueueHandle_t)pxQ;
}

static BaseType_t queue_send_impl(QueueHandle_t xQueue, const void *pvItemToQueue,
                                  TickType_t xTicksToWait, int from_isr,
                                  BaseType_t *pxHigherPrioWoken) {
    queue_cb_t *pxQ = (queue_cb_t *)xQueue;
    if (pxQ == NULL || pvItemToQueue == NULL || (!from_isr && pxCurrentTCB == NULL)) return pdFALSE;
    TickType_t xDeadline = sem_wake_tick(xTicksToWait);
    for (;;) {
        portENTER_CRITICAL();
        if (pxQ->uxCount < pxQ->uxCapacity) {
            sem_copy_bytes(pxQ->pucBuffer + pxQ->uxTail * pxQ->uxItemSize,
                           (const uint8_t *)pvItemToQueue, pxQ->uxItemSize);
            pxQ->uxTail = (pxQ->uxTail + 1u) % pxQ->uxCapacity;
            pxQ->uxCount++;
            BaseType_t woken = sem_wake_one(&pxQ->xRecvWait, pxHigherPrioWoken);
            portEXIT_CRITICAL();
            if (!from_isr && woken == pdTRUE) portYIELD();
            return pdTRUE;
        }
        if (from_isr || xTicksToWait == 0u || (int32_t)(xTickCount - xDeadline) >= 0) {
            portEXIT_CRITICAL();
            return pdFALSE;
        }
        sem_block_current_locked(&pxQ->xSendWait, xDeadline);
        if (sem_block_result(&pxQ->xSendWait) == pdFALSE) {
            return pdFALSE;   /* timeout */
        }
        /* Woken by a receive: loop to retry the copy. */
    }
}

BaseType_t xQueueSend(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait) {
    return queue_send_impl(xQueue, pvItemToQueue, xTicksToWait, 0, NULL);
}

BaseType_t xQueueSendFromISR(QueueHandle_t xQueue, const void *pvItemToQueue, BaseType_t *pxHigherPriorityTaskWoken) {
    BaseType_t xHigher = pdFALSE;
    BaseType_t xRes = queue_send_impl(xQueue, pvItemToQueue, 0u, 1, &xHigher);
    if (pxHigherPriorityTaskWoken != NULL) {
        *pxHigherPriorityTaskWoken = xHigher;
    }
    return xRes;
}

static BaseType_t queue_recv_impl(QueueHandle_t xQueue, void *pvBuffer,
                                  TickType_t xTicksToWait, int from_isr,
                                  BaseType_t *pxHigherPrioWoken) {
    queue_cb_t *pxQ = (queue_cb_t *)xQueue;
    if (pxQ == NULL || pvBuffer == NULL || (!from_isr && pxCurrentTCB == NULL)) return pdFALSE;
    TickType_t xDeadline = sem_wake_tick(xTicksToWait);
    for (;;) {
        portENTER_CRITICAL();
        if (pxQ->uxCount > 0u) {
            sem_copy_bytes((uint8_t *)pvBuffer,
                           pxQ->pucBuffer + pxQ->uxHead * pxQ->uxItemSize,
                           pxQ->uxItemSize);
            pxQ->uxHead = (pxQ->uxHead + 1u) % pxQ->uxCapacity;
            pxQ->uxCount--;
            BaseType_t woken = sem_wake_one(&pxQ->xSendWait, pxHigherPrioWoken);
            portEXIT_CRITICAL();
            if (!from_isr && woken == pdTRUE) portYIELD();
            return pdTRUE;
        }
        if (from_isr || xTicksToWait == 0u || (int32_t)(xTickCount - xDeadline) >= 0) {
            portEXIT_CRITICAL();
            return pdFALSE;
        }
        sem_block_current_locked(&pxQ->xRecvWait, xDeadline);
        if (sem_block_result(&pxQ->xRecvWait) == pdFALSE) {
            return pdFALSE;   /* timeout */
        }
        /* Woken by a send: loop to retry the copy-out. */
    }
}

BaseType_t xQueueReceive(QueueHandle_t xQueue, void *pvBuffer, TickType_t xTicksToWait) {
    return queue_recv_impl(xQueue, pvBuffer, xTicksToWait, 0, NULL);
}

BaseType_t xQueueReceiveFromISR(QueueHandle_t xQueue, void *pvBuffer, BaseType_t *pxHigherPriorityTaskWoken) {
    BaseType_t xHigher = pdFALSE;
    BaseType_t xRes = queue_recv_impl(xQueue, pvBuffer, 0u, 1, &xHigher);
    if (pxHigherPriorityTaskWoken != NULL) {
        *pxHigherPriorityTaskWoken = xHigher;
    }
    return xRes;
}
#endif /* !RAM_SCHED_TEST */
