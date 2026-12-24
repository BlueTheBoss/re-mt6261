#ifndef USB_MSC_H
#define USB_MSC_H

#include <stdint.h>

/* Bulk-Only Transport for one read-only, removable SD LUN.
 * OUT accepts one full-speed packet. IN returns its packet size,
 * including 0 for a ZLP, or -1 when there is no packet pending. */
void usb_msc_reset(void);
int usb_msc_out(const uint8_t *data, unsigned size);
int usb_msc_in(uint8_t data[64]);

#endif
