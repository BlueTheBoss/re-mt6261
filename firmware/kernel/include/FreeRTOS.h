#ifndef FREERTOS_H
#define FREERTOS_H

#include <stdint.h>

/* ========================================================================
 *  Minimal FreeRTOS-compatible headers for MT6261 (ARM7EJ-S, ARMv5TEJ)
 *  Phase C: Kernel spike.  Provides task creation, preemptive scheduling
 *  via SWI context switch, and GPT1 tick.
 * ======================================================================== */

/* Task states */
#define tskRUNNING      0u
#define tskREADY        1u
#define tskBLOCKED      2u
#define tskSUSPENDED    3u
#define tskDELETED      4u

/* Priority: 0 = lowest, configMAX_PRIORITIES-1 = highest */
#define configMAX_PRIORITIES        5u
#define configMINIMAL_STACK_SIZE    64u    /* words */
#ifndef configTOTAL_HEAP_SIZE
#define configTOTAL_HEAP_SIZE       4096u  /* bytes (was 512 - too small for 4 tasks) */
#endif
/* Cooperative contract (audit P1-8): tasks switch ONLY at vTaskDelay
 * yields; the tick ISR never switches. Conservatively advertised as
 * preemption-off so nobody assumes preemptive semantics. */
#define configUSE_PREEMPTION        0
#define configUSE_TIME_SLICING      0
#define configTICK_RATE_HZ          200u   /* 5 ms tick */

/* Time type */
typedef uint32_t TickType_t;
#define portMAX_DELAY               0xFFFFFFFFu

/* Base types */
typedef int8_t BaseType_t;
typedef uint8_t UBaseType_t;
typedef uint32_t StackType_t;

/* Task handle */
typedef struct tskTaskControlBlock *TaskHandle_t;

/* Task function prototype */
typedef void (*TaskFunction_t)(void *);

/* ========================================================================
 *  Public API (declared in task.h / queue.h / semphr.h)
 * ======================================================================== */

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

/* Called from the tick ISR */
BaseType_t xTaskIncrementTick(void);

/* Convert milliseconds to tick count */
#define pdMS_TO_TICKS( xTimeInMs ) ( (TickType_t) ( ( (uint32_t) ( xTimeInMs ) * (uint32_t) configTICK_RATE_HZ ) / (uint32_t) 1000u ) )

#endif /* FREERTOS_H */
