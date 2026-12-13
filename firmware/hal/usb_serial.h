#ifndef USB_SERIAL_H
#define USB_SERIAL_H

#include <stdint.h>

void usb_serial_init(void);
void usb_service(void);
int  usb_is_connected(void);
int  usb_is_configured(void);
void usb_flush(void);
void usb_putc(char c);
void usb_write_raw(const uint8_t *data, uint32_t len);
void usb_puts(const char *s);
int  usb_available(void);
int  usb_getc(void);
int  usb_rx_take_reset(void);
void usb_printf(const char *fmt, ...);
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
void usb_debug_dump(void);
#endif

#endif /* USB_SERIAL_H */
