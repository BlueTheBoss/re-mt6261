#include "FreeRTOS.h"
#include "semphr.h"

/* Binary semaphore implementation lives in tasks.c (it needs the
 * static list helpers uxListRemove/vListInsertEnd). This TU keeps
 * the traditional file layout; see tasks.c "Binary semaphore". */
