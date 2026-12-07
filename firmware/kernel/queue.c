#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

/* Minimal queue stub - full implementation deferred */
BaseType_t xQueueCreate(uint8_t ucQueueLength, uint32_t ulItemSize) {
    (void)ucQueueLength;
    (void)ulItemSize;
    return pdFAIL;
}

BaseType_t xQueueSend(QueueHandle_t xQueue, const void *pvItemToQueue, TickType_t xTicksToWait) {
    (void)xQueue;
    (void)pvItemToQueue;
    (void)xTicksToWait;
    return pdFAIL;
}

BaseType_t xQueueReceive(QueueHandle_t xQueue, void *pvBuffer, TickType_t xTicksToWait) {
    (void)xQueue;
    (void)pvBuffer;
    (void)xTicksToWait;
    return pdFAIL;
}
