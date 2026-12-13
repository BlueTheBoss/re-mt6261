#ifndef LIST_H
#define LIST_H

#include <stddef.h>
#include "FreeRTOS.h"

/* List item - links TCBs into ready/delayed lists */
typedef struct xLIST_ITEM {
    volatile TickType_t xItemValue;              /* Sort value (tick for delayed) */
    struct xLIST_ITEM *pxNext;                   /* Next item in list */
    struct xLIST_ITEM *pxPrevious;               /* Previous item */
    void *pvOwner;                               /* Owning TCB */
    void *pvContainer;                           /* Containing list */
} ListItem_t;

/* List structure */
typedef struct xLIST {
    volatile UBaseType_t uxNumberOfItems;        /* Number of items */
    ListItem_t *pxIndex;                         /* Current index for iteration */
    ListItem_t xListEnd;                         /* End marker */
} List_t;

/* Initialize a list item */
static inline void vListInitialiseItem(ListItem_t *pxItem) {
    pxItem->pxNext = NULL;
    pxItem->pxPrevious = NULL;
    pxItem->pvOwner = NULL;
    pxItem->pvContainer = NULL;
}

/* Initialize a list */
static inline void vListInitialise(List_t *pxList) {
    pxList->pxIndex = &pxList->xListEnd;
    pxList->uxNumberOfItems = 0u;
    pxList->xListEnd.pxNext = &pxList->xListEnd;
    pxList->xListEnd.pxPrevious = &pxList->xListEnd;
    pxList->xListEnd.xItemValue = portMAX_DELAY;
    pxList->xListEnd.pvOwner = NULL;
    pxList->xListEnd.pvContainer = pxList;
}

#endif /* LIST_H */
