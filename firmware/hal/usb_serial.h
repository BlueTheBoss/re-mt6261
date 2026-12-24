#ifndef USB_SERIAL_H
#define USB_SERIAL_H

#include <stdint.h>

void usb_serial_init(void);
void usb_service(void);

enum { USB_FUNCTION_CHARGE = 0, USB_FUNCTION_STORAGE = 1, USB_FUNCTION_CDC = 2 };
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST) && !defined(DUMP_BUILD)
void usb_set_function(uint8_t function);
void usb_storage_poll(void);
int usb_storage_active(void);
#endif
int  usb_is_connected(void);
int  usb_is_configured(void);
void usb_flush(void);
void usb_putc(char c);
void usb_write_raw(const uint8_t *data, uint32_t len);
void usb_puts(const char *s);
int  usb_available(void);
int  usb_getc(void);
int  usb_rx_take_reset(void);
/* Raw RX capture for the self-update path: while armed, the endpoint
 * handler copies incoming OUT payload directly to dst (up to len bytes)
 * instead of the console line ring, so large binary streams cannot
 * overflow the ring. Poll usb_rx_capture_left() until 0. */
void     usb_rx_capture_begin(uint8_t *dst, uint32_t len);
uint32_t usb_rx_capture_left(void);
void     usb_rx_capture_abort(void);
void usb_printf(const char *fmt, ...);
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
void usb_debug_dump(void);
#endif

#endif /* USB_SERIAL_H */
