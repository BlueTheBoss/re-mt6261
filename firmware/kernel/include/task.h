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
void vTaskDelete(TaskHandle_t pxTaskToDelete);
void vTaskDelay(TickType_t xTicksToDelay);

TickType_t xTaskGetTickCount(void);
void vTaskListsInitialise(void);

/* Called from the tick ISR */
BaseType_t xTaskIncrementTick(void);

#endif /* TASK_H */
