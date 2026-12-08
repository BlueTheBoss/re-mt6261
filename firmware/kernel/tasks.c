#include "FreeRTOS.h"
#include "task.h"
#include "list.h"
#include "portmacro.h"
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
volatile uint32_t g_tick_from_spin = 0u;   /* DIAG: ticks advanced by GPT4 fallback (audit P0-1) */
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
        /* All tasks are delayed: wait with IRQs ENABLED (audit
         * P0-1/P0-2). GPT1 ISR is the sole tick source; the GPT4
         * fallback fires only if the tick count has not advanced
         * in >=5 ms (masked re-check). The old masked spin
         * incremented unconditionally and the latched GPT1 IRQ
         * double-counted on unmask (delays ran ~33% fast). */
        {
            static uint32_t ulLastTickPoll = 0u;
            static uint32_t ulTickAtPoll = 0u;
            extern volatile uint32_t g_spin_polls;     /* DIAG */
            extern volatile uint32_t g_tick_from_spin; /* DIAG */
            portEnableInterrupts();
            uint32_t now = GPT4_DAT;
            if ((uint32_t)(now - ulLastTickPoll) >= 5u * GPT4_TICKS_MS) {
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

void vListInsertEnd(List_t *pxList, ListItem_t *pxNewListItem) {
    ListItem_t *pxIndex = pxList->pxIndex;
    pxNewListItem->pxNext = pxIndex->pxNext;
    pxNewListItem->pxPrevious = pxIndex;
    pxIndex->pxNext->pxPrevious = pxNewListItem;
    pxIndex->pxNext = pxNewListItem;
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
    pxNewTCB->pxTopOfStack = pxPortInitialiseStack(pxStack + usStackDepth - 1u,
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

    if (xSchedulerRunning == pdFALSE) {
        ListItem_t *pxItem = &xReadyTasksList[uxPriority].xListEnd;
        while (pxItem->pxNext != &xReadyTasksList[uxPriority].xListEnd) {
            pxItem = pxItem->pxNext;
        }
        pxNewTCB->xStateListItem.pxNext = &xReadyTasksList[uxPriority].xListEnd;
        pxNewTCB->xStateListItem.pxPrevious = pxItem;
        pxNewTCB->xStateListItem.pvContainer = &xReadyTasksList[uxPriority];
        pxItem->pxNext->pxPrevious = &pxNewTCB->xStateListItem;
        pxItem->pxNext = &pxNewTCB->xStateListItem;
        xReadyTasksList[uxPriority].uxNumberOfItems++;
    } else {
        vListInsertEnd(&xReadyTasksList[uxPriority], &pxNewTCB->xStateListItem);
    }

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
        vListInsertEnd(pxDelayedTaskList, &pxCurrentTCB->xStateListItem);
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
        inf->pxTopOfStack = t->pxTopOfStack;
        inf->usStackDepth = t->usStackDepth;
        inf->ulRunCount = t->ulRunCount;
        inf->ulMaxLoopPeriodGPT4 = t->ulMaxLoopPeriodGPT4;
        inf->ulMaxExecGPT4 = t->ulMaxExecGPT4;
        inf->ulOverrunCount = t->ulOverrunCount;
        inf->ulDelayCount = t->ulDelayCount;
        inf->ulMaxWakeLateness = t->ulMaxWakeLateness;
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
        vListInsertEnd(pxDelayedTaskList, &pxCurrentTCB->xStateListItem);
        *pxPrevWakeTime = xWakeTime;
        portEXIT_CRITICAL();
        portYIELD();
    } else {
        *pxPrevWakeTime = xTickCount;   /* overdue: resync, no burst */
        portEXIT_CRITICAL();
    }
}
#endif /* !RAM_SCHED_TEST */
