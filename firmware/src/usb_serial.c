#include <stdarg.h>
#include "mt6261.h"
#include "usb_serial.h"

#define USB_MODE_OUT 0
#define USB_MODE_IN  1

static uint8_t recv_bfr[64] __attribute__((aligned(4)));
static int recv_size = 0;
static int recv_offset = 0;
static int send_cur = 0;
static uint8_t tx_online = 0;

static void usb_set_mode(uint8_t epnum, int in) {
    USB_CTRL_INDEX = epnum;
    uint8_t csr2 = USB_CTRL_EP_INCSR2;
    if (in) {
        if (!(csr2 & USB_EP_INCSR2_MODE)) {
            USB_CTRL_EP_INCSR2 = (uint8_t)(csr2 | USB_EP_INCSR2_MODE);
        }
    } else {
        if (csr2 & USB_EP_INCSR2_MODE) {
            USB_CTRL_EP_INCSR2 = (uint8_t)(csr2 & ~USB_EP_INCSR2_MODE);
        }
    }
}

void usb_flush(void) {
    if (send_cur == 0) {
        return;
    }
    if (!tx_online || USB_CTRL_FADDR == 0u) {
        /* Avoid blocking when booted without an enumerated USB host */
        USB_CTRL_INDEX = 1u;
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
        send_cur = 0;
        return;
    }

    usb_set_mode(1u, USB_MODE_IN);
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_INPKTRDY;

    /* Mentor MUSB INTRIN is clear-on-read; wait with bounded timeout */
    uint32_t timeout = 400000u;
    while (timeout > 0u) {
        if (USB_CTRL_INTRIN & USB_INTRINE_EP1_IN) {
            break;
        }
        timeout--;
    }
    if (timeout == 0u) {
        /* Host isn't draining EP1 IN yet; drop wait until next active RX */
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
    }

    usb_set_mode(1u, USB_MODE_OUT);
    send_cur = 0;
}

static void usb_receive_packet(void) {
    USB_CTRL_INDEX = 1u;
    if (!(USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY)) {
        return;
    }

    uint16_t cnt = (uint16_t)(USB_CTRL_EP_COUNT1 | ((uint16_t)(USB_CTRL_EP_COUNT2 & 0x03u) << 8));
    if (cnt > (uint16_t)sizeof(recv_bfr)) {
        cnt = (uint16_t)sizeof(recv_bfr);
    }

    for (uint16_t i = 0; i < cnt; i++) {
        recv_bfr[i] = REG8(USB_CTRL_EP1_FIFO_DB0);
    }
    recv_size = (int)cnt;
    recv_offset = 0;
    tx_online = 1;

    /* Clear RXPKTRDY */
    USB_CTRL_EP_OUTCSR1 = 0u;
}

static void usb_poll(void) {
    (void)USB_CTRL_INTRUSB;
    (void)USB_CTRL_INTROUT;
    if (send_cur > 0) {
        usb_flush();
    }
    USB_CTRL_INDEX = 1u;
    if (USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY) {
        usb_receive_packet();
    }
}

void usb_serial_init(void) {
    recv_size = 0;
    recv_offset = 0;
    send_cur = 0;
    tx_online = (USB_CTRL_FADDR != 0u) ? 1u : 0u;

    USB_CTRL_CON |= USB_CTRL_CON_NULLPKT_FIX;

    /* Drain any stale interrupt flags from BROM / simple_da */
    (void)USB_CTRL_INTROUT;
    (void)USB_CTRL_INTRIN;
    (void)USB_CTRL_INTRUSB;

    USB_CTRL_INTROUTE = 0u;
    (void)USB_CTRL_INTROUTE;
    USB_CTRL_INTRINE = 0u;
    (void)USB_CTRL_INTRINE;

    USB_CTRL_INTROUTE = USB_INTROUTE_EP1_OUT;
    USB_CTRL_INTRINE = USB_INTRINE_EP1_IN | USB_INTRINE_EP0;

    USB_CTRL_INDEX = 1u;
    USB_CTRL_EP_INMAXP = 64u;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
    USB_CTRL_EP_INCSR2 = 0u;

    usb_set_mode(1u, USB_MODE_OUT);
    usb_poll();
}

static void usb_putc_raw(char c, int flush_now) {
    if (!tx_online && USB_CTRL_FADDR != 0u) {
        tx_online = 1u;
    }
    if (!tx_online) {
        return;
    }
    REG8(USB_CTRL_EP1_FIFO_DB0) = (uint8_t)c;
    send_cur++;
    if (flush_now || send_cur >= 64) {
        usb_flush();
    }
}

void usb_putc(char c) {
    if (c == '\n') {
        usb_putc_raw('\r', 0);
    }
    usb_putc_raw(c, 1);
}

void usb_puts(const char *s) {
    while (*s) {
        if (*s == '\n') {
            usb_putc_raw('\r', 0);
        }
        usb_putc_raw(*s++, 0);
    }
    usb_flush();
}

int usb_available(void) {
    if (recv_size == 0) {
        usb_poll();
    }
    return recv_size > 0;
}

int usb_getc(void) {
    while (recv_size == 0) {
        usb_poll();
    }
    recv_size--;
    return (int)recv_bfr[recv_offset++];
}

static void print_uint(uint32_t val, uint32_t base, int width, char pad, int upper) {
    char buf[16];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    do {
        buf[n++] = digits[val % base];
        val /= base;
    } while (val != 0u && n < (int)sizeof(buf));

    for (int i = n; i < width; i++) {
        usb_putc_raw(pad, 0);
    }
    while (n > 0) {
        usb_putc_raw(buf[--n], 0);
    }
}

void usb_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);

    while (*fmt) {
        if (*fmt != '%') {
            if (*fmt == '\n') {
                usb_putc_raw('\r', 0);
            }
            usb_putc_raw(*fmt++, 0);
            continue;
        }
        fmt++;
        char pad = ' ';
        int width = 0;
        if (*fmt == '0') {
            pad = '0';
            fmt++;
        }
        while (*fmt >= '0' && *fmt <= '9') {
            width = width * 10 + (*fmt - '0');
            fmt++;
        }
        switch (*fmt) {
        case 'c': {
            char c = (char)va_arg(ap, int);
            usb_putc_raw(c, 0);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s) {
                if (*s == '\n') usb_putc_raw('\r', 0);
                usb_putc_raw(*s++, 0);
            }
            break;
        }
        case 'd': {
            int32_t v = va_arg(ap, int32_t);
            if (v < 0) {
                usb_putc_raw('-', 0);
                /* Avoid signed overflow for INT32_MIN. */
                print_uint((uint32_t)(-(v + 1)) + 1u, 10u,
                           width > 0 ? width - 1 : 0, pad, 0);
            } else {
                print_uint((uint32_t)v, 10u, width, pad, 0);
            }
            break;
        }
        case 'u':
            print_uint(va_arg(ap, uint32_t), 10u, width, pad, 0);
            break;
        case 'x':
            print_uint(va_arg(ap, uint32_t), 16u, width, pad, 0);
            break;
        case 'X':
            print_uint(va_arg(ap, uint32_t), 16u, width, pad, 1);
            break;
        case '%':
            usb_putc_raw('%', 0);
            break;
        case '\0':
            fmt--;
            break;
        default:
            usb_putc_raw('%', 0);
            usb_putc_raw(*fmt, 0);
            break;
        }
        fmt++;
    }

    va_end(ap);
    usb_flush();
}
