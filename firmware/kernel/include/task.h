#ifndef TASK_H
#define TASK_H

#include "FreeRTOS.h"
#include "list.h"

#define pdTRUE          ((BaseType_t)1)
#define pdFALSE         ((BaseType_t)0)
#define pdPASS          (pdTRUE)
#define pdFAIL          (pdFALSE)

#define configMAX_TASK_NAME_LEN     16u

/* Task control block */
typedef struct tskTaskControlBlock {
    volatile StackType_t *pxTopOfStack;  /* Last used stack location */
    ListItem_t xStateListItem;           /* List item for state list */
    ListItem_t xEventListItem;           /* List item for event list */
    uint32_t uxPriority;                 /* Task priority */
    StackType_t *pxStack;                /* Start of stack */
    char pcTaskName[ configMAX_TASK_NAME_LEN ];  /* Task name */
    volatile uint32_t ulNotifiedValue;   /* Task notification value */
    uint8_t ucNotifyState;               /* Task notification state */
    /* Instrumentation (audit r3 §8; appended so existing offsets stay).
     * Excluded from the RAM-sched test image (10 KB window). */
#ifndef RAM_SCHED_TEST
    uint16_t usStackDepth;               /* words, set at create */
    uint16_t usStackHWMWords;            /* cached free-words watermark */
    uint32_t ulRunCount;                 /* times picked by scheduler */
    uint32_t ulLastLoopGPT4;
    uint32_t ulLoopStartGPT4;
    uint32_t ulMaxLoopPeriodGPT4;
    uint32_t ulMaxExecGPT4;
    uint32_t ulOverrunCount;
    uint32_t ulLoopBudgetGPT4;           /* 0 = none */
    uint32_t ulDelayCount;
    uint32_t ulMaxWakeLateness;
    uint32_t xLastWakeTick;
    uint32_t ulWDTripCount;
    uint32_t ulWDTripped;              /* latched until next loop begin */
#endif
} tskTCB;
typedef tskTCB TCB_t;

/* Public API */
BaseType_t xTaskCreate(TaskFunction_t pxTaskCode,
                       const char *const pcName,
                       uint16_t usStackDepth,
                       void *pvParameters,
                       UBaseType_t uxPriority,
                       TaskHandle_t *pxCreatedTask);

void vTaskStartScheduler(void);
void vTaskEndScheduler(void);
/* NOT SUPPORTED (deliberate): this cooperative kernel has no idle task,
 * so deleting the running task could not safely reclaim its own stack.
 * vTaskDelete is a no-op; task functions must never return (they land in
 * vTaskExitStub, which parks them with vTaskDelay forever). */
void vTaskDelete(TaskHandle_t pxTaskToDelete);
void vTaskDelay(TickType_t xTicksToDelay);

TickType_t xTaskGetTickCount(void);
void vTaskListsInitialise(void);
#ifdef RAM_SCHED_TEST
#define vTaskDelayUntil(pxPrevWakeTime, xPeriodTicks) vTaskDelay(xPeriodTicks)
#else
void vTaskDelayUntil(TickType_t *pxPrevWakeTime, TickType_t xPeriodTicks);
#endif

/* Kernel introspection for diagnostics (snapshot under critical section;
 * printing happens in caller context after the copy). */
#define KTS_READY    0u
#define KTS_BLOCKED  1u
#define KTS_RUNNING  2u
typedef struct {
    char pcName[configMAX_TASK_NAME_LEN];
    uint32_t uxPriority;
    uint32_t state;
    uint32_t xWakeTick;
    StackType_t *pxStack;
    StackType_t *pxTopOfStack;
    uint16_t usStackDepth;
    uint16_t usStackHWMWords;
    uint32_t ulRunCount;
    uint32_t ulMaxLoopPeriodGPT4;
    uint32_t ulMaxExecGPT4;
    uint32_t ulOverrunCount;
    uint32_t ulDelayCount;
    uint32_t ulMaxWakeLateness;
    uint32_t ulWDTripCount;
} kernel_task_info_t;
uint32_t kernel_task_snapshot(kernel_task_info_t *out, uint32_t max);
void xTaskSetLoopBudgetByName(const char *pcName, uint32_t ulBudgetGPT4Ticks);
uint32_t kernel_watchdog_trips(void);
uint32_t kernel_watchdog_health(uint32_t *out_tick, uint32_t *out_gpt4, uint32_t *out_tcb);
uint8_t kernel_watchdog_wedged(void);

extern volatile tskTCB *volatile pxCurrentTCB;

/* Per-loop instrumentation: call BEGIN at loop top, END before delay.
 * GPT4 ticks are 38.4 ns; periods convert via GPT4_TICKS_MS.
 * No-op in the RAM-sched test image (10 KB window is text-critical). */
#ifdef RAM_SCHED_TEST
#define TASK_LOOP_BEGIN() do { } while (0)
#define TASK_LOOP_END() do { } while (0)
#else
#define TASK_LOOP_BEGIN() do { \
    tskTCB *_t = (tskTCB *)pxCurrentTCB; \
    if (_t != NULL) { \
        uint32_t _n = GPT4_DAT; \
        if (_t->ulLastLoopGPT4 != 0u) { \
            uint32_t _p = (uint32_t)(_n - _t->ulLastLoopGPT4); \
            if (_p > _t->ulMaxLoopPeriodGPT4) _t->ulMaxLoopPeriodGPT4 = _p; \
            if (_t->ulLoopBudgetGPT4 != 0u && _p > _t->ulLoopBudgetGPT4) _t->ulOverrunCount++; \
        } \
        _t->ulLastLoopGPT4 = _n; \
        _t->ulLoopStartGPT4 = _n; \
        _t->ulWDTripped = 0u; \
    } } while (0)
#define TASK_LOOP_END() do { \
    tskTCB *_t = (tskTCB *)pxCurrentTCB; \
    if (_t != NULL && _t->ulLoopStartGPT4 != 0u) { \
        uint32_t _e = (uint32_t)(GPT4_DAT - _t->ulLoopStartGPT4); \
        if (_e > _t->ulMaxExecGPT4) _t->ulMaxExecGPT4 = _e; \
    } } while (0)
#endif /* !RAM_SCHED_TEST */

/* Called from the tick ISR */
BaseType_t xTaskIncrementTick(void);

#endif /* TASK_H */
