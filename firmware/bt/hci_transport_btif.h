#ifndef HCI_TRANSPORT_BTIF_H
#define HCI_TRANSPORT_BTIF_H

#include "hci_transport.h"

/* HCI transport over the MT6261 on-die BT core's BTIF FIFO
 * (hal/btif.c). The controller stream is H4-shaped: the packet type
 * byte precedes every packet, so this is a polled H4 reader/writer
 * with no UART framing, baudrate change, or eHCILL sleep handshake. */
const hci_transport_t * hci_transport_btif_instance(void);

#endif /* HCI_TRANSPORT_BTIF_H */
