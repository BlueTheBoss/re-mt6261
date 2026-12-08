#include <stdarg.h>
#include "hal/mt6261.h"
#include "hal/usb_serial.h"

#define USB_MODE_OUT 0
#define USB_MODE_IN  1

static uint8_t recv_bfr[64] __attribute__((aligned(4)));
static int recv_size = 0;
static int recv_offset = 0;
static int send_cur = 0;
static uint8_t tx_online = 0;
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
static uint32_t usb_flush_drop_cnt = 0, usb_flush_drop_bytes = 0;   /* diag: silent-loss counters (audit r3) */
static uint32_t usb_rx_drop_cnt = 0, usb_rx_drop_bytes = 0;
#endif

#if defined(FLASH_BUILD)
static uint8_t usb_configured = 0;
static uint8_t pending_addr = 0;
static uint8_t addr_seen_pkt = 0u;
static uint8_t ep0_state = 0; /* 0=IDLE, 1=TX, 2=RX_LINE_CODING */
static const uint8_t *ep0_tx_ptr = 0;
static uint16_t ep0_tx_rem = 0;
static uint8_t line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08 }; /* 115200 8N1 */
static uint32_t usb_rst_cnt = 0;
static uint32_t usb_ep0_cnt = 0;
static uint32_t usb_tx_cnt = 0;
static uint32_t usb_rx_cnt = 0;

static const uint8_t dev_desc[18] = {
    18, 0x01, 0x10, 0x01, /* bLength, DEVICE, USB 1.10 */
    0x02, 0x00, 0x00, 64, /* CDC, SubClass 0, Proto 0, EP0 max 64 */
    0x8D, 0x0E, 0x03, 0x00, /* VID 0x0E8D (MediaTek), PID 0x0003 (CDC-ACM) */
    0x00, 0x01, 1, 2, 3, 1  /* bcdDevice 1.00, iMfg, iProd, iSer, 1 cfg */
};

static const uint8_t cfg_desc[67] = {
    /* Configuration Descriptor (9) */
    9, 0x02, 67, 0, 2, 1, 0, 0x80, 50,
    /* Interface 0: CDC Communication (9) */
    9, 0x04, 0, 0, 1, 0x02, 0x02, 0x01, 0,
    /* CDC Header Functional (5) */
    5, 0x24, 0x00, 0x10, 0x01,
    /* CDC Call Management (5) */
    5, 0x24, 0x01, 0x00, 0x01,
    /* CDC ACM (4) */
    4, 0x24, 0x02, 0x02,
    /* CDC Union (5) */
    5, 0x24, 0x06, 0x00, 0x01,
    /* Endpoint 2 IN Interrupt (7) */
    7, 0x05, 0x82, 0x03, 16, 0, 10,
    /* Interface 1: CDC Data (9) */
    9, 0x04, 1, 0, 2, 0x0A, 0x00, 0x00, 0,
    /* Endpoint 1 IN Bulk (7) */
    7, 0x05, 0x81, 0x02, 64, 0, 0,
    /* Endpoint 1 OUT Bulk (7) */
    7, 0x05, 0x01, 0x02, 64, 0, 0
};

static const uint8_t str0_desc[4]  = { 4, 0x03, 0x09, 0x04 };
static const uint8_t str1_desc[10] = { 10, 0x03, 'L',0, 'a',0, 'v',0, 'a',0 };
static const uint8_t str2_desc[24] = {
    24, 0x03, 'M',0,'T',0,'6',0,'2',0,'6',0,'1',0,' ',0,'U',0,'S',0,'B',0,'0',0
};
static const uint8_t str3_desc[10] = { 10, 0x03, '0',0, '0',0, '0',0, '1',0 };
#endif /* FLASH_BUILD */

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

/* Endpoint setup (FLASH build only: RAM boot leaves enumeration to BROM) */
#if defined(FLASH_BUILD)
static void usb_init_ep1(void) {
    USB_CTRL_INDEX = 1u;
    USB_CTRL_EP_INMAXP = 64u;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO | USB_EP_INCSR1_CLRDATATOG;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
    USB_CTRL_EP_INCSR2 = 0u;

    USB_CTRL_EP_OUTMAXP = 64u;
    USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_FLUSHFIFO | USB_EP_OUTCSR1_CLRDATATOG;
    USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_FLUSHFIFO;
    USB_CTRL_EP_OUTCSR2 = 0u;

    USB_CTRL_INDEX = 2u;
    USB_CTRL_EP_INMAXP = 16u;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO | USB_EP_INCSR1_CLRDATATOG;
    USB_CTRL_EP_INCSR2 = USB_EP_INCSR2_MODE;

    usb_set_mode(1u, USB_MODE_OUT);
}

/* Full bus-reset recovery. A replug makes the host issue a USB reset; the
 * core keeps FADDR/FIFO state from the previous session, so every endpoint
 * (including EP0, which is easy to forget) must be flushed and re-armed or
 * the next GET_DESCRIPTOR is answered from a stale FIFO and enumeration
 * silently dies. */
static void usb_bus_reset(void) {
    usb_rst_cnt++;
    ep0_state = 0u;
    pending_addr = 0u;
    usb_configured = 0u;
    ep0_tx_ptr = 0;
    ep0_tx_rem = 0u;

    tx_online = 0u;
    send_cur = 0;
    recv_size = 0;
    recv_offset = 0;

    USB_CTRL_FADDR = 0u;

    /* EP0: drop any half-finished control transfer. */
    USB_CTRL_INDEX = 0u;
    USB_CTRL_EP_INCSR1 = (uint8_t)(USB_EP_INCSR1_FLUSHFIFO | USB_EP_INCSR1_CLRDATATOG);
    USB_CTRL_EP_INCSR1 = 0u;

    usb_init_ep1();

    /* Re-assert soft-connect and the full-speed power state. */
    USB_CTRL_CON |= USB_CTRL_CON_DPPULLUP | USB_CTRL_CON_NULLPKT_FIX;
    USB_CTRL_POWER = 0x11u; /* SUSPENAB | SWRSTENAB */
    USB_CTRL_INTRUSBE = USB_INTRUSB_SUSPEND | USB_INTRUSB_RESUME | USB_INTRUSB_RESET;
    USB_CTRL_INDEX = 1u;   /* EP1 invariant: usb_putc_raw assumes INDEX==1 (F6/F7) */
}

static void ep0_send_chunk(void) {
    USB_CTRL_INDEX = 0u;
    uint16_t n = ep0_tx_rem;
    if (n > 64u) n = 64u;
    for (uint16_t i = 0u; i < n; i++) {
        REG8(USB_CTRL_EP0_FIFO_DB0) = ep0_tx_ptr[i];
    }
    ep0_tx_ptr += n;
    ep0_tx_rem -= n;
    if (ep0_tx_rem == 0u) {
        ep0_state = 0u;
        USB_CTRL_EP_INCSR1 = USB_EP0_CSR_INPKTRDY | USB_EP0_CSR_DATAEND;
    } else {
        USB_CTRL_EP_INCSR1 = USB_EP0_CSR_INPKTRDY;
    }
}

static void ep0_start_tx(const uint8_t *buf, uint16_t len, uint16_t wLength) {
    if (len > wLength) len = wLength;
    ep0_tx_ptr = buf;
    ep0_tx_rem = len;
    ep0_state = 1u;
    ep0_send_chunk();
}

static void usb_ep0_service_inner(void) {
    USB_CTRL_INDEX = 0u;
    uint8_t csr = USB_CTRL_EP_INCSR1;

    if (csr & USB_EP0_CSR_SENTSTALL) {
        USB_CTRL_EP_INCSR1 = (uint8_t)(csr & ~USB_EP0_CSR_SENTSTALL);
        ep0_state = 0u;
    }
    if (csr & USB_EP0_CSR_SETUPEND) {
        USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SSETUPEND;
        ep0_state = 0u;
    }
    /* Staged apply: switch FADDR only after the status stage's INPKTRDY
     * has been seen set-then-clear. Immediate apply races at the USB
     * task's 10 ms poll cadence (device stops answering at address 0
     * before the host's next SETUP) — proven by F2 discriminator
     * 2026-12-08 (enumerates staged, -71 immediate, both ports). */
    if (pending_addr != 0u) {
        if (csr & USB_EP0_CSR_INPKTRDY) {
            addr_seen_pkt = 1u;
        } else if (addr_seen_pkt) {
            USB_CTRL_FADDR = pending_addr;
            pending_addr = 0u;
            addr_seen_pkt = 0u;
        }
    }

    if (ep0_state == 1u) {
        if (!(csr & USB_EP0_CSR_INPKTRDY)) {
            ep0_send_chunk();
        }
        return;
    }

    if (!(csr & USB_EP0_CSR_OUTPKTRDY)) {
        return;
    }

    uint8_t cnt = USB_CTRL_EP_COUNT1;
    if (ep0_state == 2u) {
        for (uint8_t i = 0u; i < cnt && i < 7u; i++) {
            line_coding[i] = REG8(USB_CTRL_EP0_FIFO_DB0);
        }
        for (uint8_t i = 7u; i < cnt; i++) {
            (void)REG8(USB_CTRL_EP0_FIFO_DB0);
        }
        ep0_state = 0u;
        USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
        return;
    }

    if (cnt < 8u) {
        for (uint8_t i = 0u; i < cnt; i++) (void)REG8(USB_CTRL_EP0_FIFO_DB0);
        USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY;
        return;
    }

    uint8_t req[8];
    for (uint8_t i = 0u; i < 8u; i++) req[i] = REG8(USB_CTRL_EP0_FIFO_DB0);
    for (uint8_t i = 8u; i < cnt; i++) (void)REG8(USB_CTRL_EP0_FIFO_DB0);

    uint8_t bmReq = req[0];
    uint8_t bReq  = req[1];
    uint16_t wVal = (uint16_t)req[2] | ((uint16_t)req[3] << 8);
    uint16_t wLen = (uint16_t)req[6] | ((uint16_t)req[7] << 8);
    usb_ep0_cnt++;

    if ((bmReq & 0x60u) == 0x00u) {
        /* Standard Requests */
        if (bReq == 0x06u) { /* GET_DESCRIPTOR */
            uint8_t dtype = (uint8_t)(wVal >> 8);
            uint8_t didx  = (uint8_t)(wVal & 0xFFu);
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY;
            if (dtype == 0x01u) {
                ep0_start_tx(dev_desc, sizeof(dev_desc), wLen);
                return;
            } else if (dtype == 0x02u) {
                ep0_start_tx(cfg_desc, sizeof(cfg_desc), wLen);
                return;
            } else if (dtype == 0x03u) {
                if (didx == 0u)      { ep0_start_tx(str0_desc, sizeof(str0_desc), wLen); return; }
                else if (didx == 1u) { ep0_start_tx(str1_desc, sizeof(str1_desc), wLen); return; }
                else if (didx == 2u) { ep0_start_tx(str2_desc, sizeof(str2_desc), wLen); return; }
                else if (didx == 3u) { ep0_start_tx(str3_desc, sizeof(str3_desc), wLen); return; }
            }
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SENDSTALL;
            return;
        } else if (bReq == 0x05u) { /* SET_ADDRESS */
            pending_addr = (uint8_t)(wVal & 0x7Fu);
            addr_seen_pkt = 0u;
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
        } else if (bReq == 0x09u) { /* SET_CONFIGURATION */
            usb_configured = (uint8_t)(wVal & 0xFFu);
            usb_init_ep1();
            if (usb_configured) tx_online = 1u;
            USB_CTRL_INDEX = 0u;
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
        } else if (bReq == 0x08u) { /* GET_CONFIGURATION */
            static uint8_t cfg_val;
            cfg_val = usb_configured;
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY;
            ep0_start_tx(&cfg_val, 1u, wLen);
            return;
        } else if (bReq == 0x00u) { /* GET_STATUS */
            static const uint8_t z2[2] = { 0u, 0u };
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY;
            ep0_start_tx(z2, 2u, wLen);
            return;
        } else if (bReq == 0x0Bu || bReq == 0x01u || bReq == 0x03u) {
            /* SET_INTERFACE / CLEAR_FEATURE / SET_FEATURE: no-op success
             * (was stall; Linux tolerates, stricter hosts may not) */
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
        }
    } else if ((bmReq & 0x60u) == 0x20u) {
        /* CDC Class Requests */
        if (bReq == 0x20u && wLen > 0u) { /* SET_LINE_CODING */
            ep0_state = 2u;
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY;
            return;
        } else if (bReq == 0x21u) { /* GET_LINE_CODING */
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY;
            ep0_start_tx(line_coding, 7u, wLen);
            return;
        } else if (bReq == 0x22u) { /* SET_CONTROL_LINE_STATE */
            tx_online = (wVal & 1u) ? 1u : 0u;   /* DTR clear parks TX (was set-only) */
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
        }
    }

    USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_SENDSTALL | USB_EP0_CSR_DATAEND;
}
#endif /* FLASH_BUILD */

#if defined(FLASH_BUILD)
static void usb_ep0_service(void) {
    usb_ep0_service_inner();
    USB_CTRL_INDEX = 1u;   /* restore EP1 invariant on every exit path (F6) */
}
#endif

void usb_flush(void) {
    if (send_cur == 0) {
        return;
    }
    if (!tx_online || USB_CTRL_FADDR == 0u) {
        USB_CTRL_INDEX = 1u;
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
        send_cur = 0;
        return;
    }

    usb_set_mode(1u, USB_MODE_IN);
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_INPKTRDY;

    /* Poll INPKTRDY directly (clear-on-read INTRIN can be drained by EP0 polling) */
    uint32_t timeout = 60000u;
    while (timeout > 0u) {
        if (!(USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY)) {
            break;
        }
        timeout--;
    }
    if (timeout == 0u) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        usb_flush_drop_cnt++;
        usb_flush_drop_bytes += (uint32_t)send_cur;
#endif
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
#if !defined(FLASH_BUILD)
        tx_online = 0u;
#endif
    } else {
#if defined(FLASH_BUILD)
        usb_tx_cnt += (uint32_t)send_cur;
#endif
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

    /* Never overwrite an unread packet: drain-and-drop instead (F6).
     * Unread iff bytes remain (recv_size is remaining-count, decremented
     * by usb_getc — the old recv_size>recv_offset test was wrong in the
     * packet's second half). */
    int unread = (recv_size > 0) ? 1 : 0;
    for (uint16_t i = 0; i < cnt; i++) {
        uint8_t b = REG8(USB_CTRL_EP1_FIFO_DB0);
        if (!unread) recv_bfr[i] = b;
    }
    if (!unread) {
        recv_size = (int)cnt;
        recv_offset = 0;
        tx_online = 1;
#if defined(FLASH_BUILD)
        usb_rx_cnt += (uint32_t)cnt;
#endif
    } else {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        usb_rx_drop_cnt++;
        usb_rx_drop_bytes += (uint32_t)cnt;
#endif
    }

    USB_CTRL_EP_OUTCSR1 = 0u;
}

void usb_service(void) {
    uint8_t intrusb = USB_CTRL_INTRUSB;
    (void)USB_CTRL_INTROUT;

    if (intrusb & USB_INTRUSB_RESET) {
#if defined(FLASH_BUILD)
        usb_bus_reset();
        (void)USB_CTRL_INTRIN;
        return;   /* nothing else in this sample is meaningful */
#else
        tx_online = 0u;
        send_cur = 0;
        recv_size = 0;
#endif
    } else if (intrusb & USB_INTRUSB_SUSPEND) {
        /* Host suspended the bus: stop queueing until it talks to us again */
        tx_online = 0u;
    } else if (intrusb & USB_INTRUSB_RESUME) {
#if defined(FLASH_BUILD)
        if (usb_configured) tx_online = 1u;
#endif
    }

#if defined(FLASH_BUILD)
    /* Fallback: some replug paths never raise INTRUSB_RESET in our polling
     * window but the core still zeroes FADDR. Treat "configured device with
     * address 0" as a reset instead of printing into a dead endpoint. */
    if (usb_configured && USB_CTRL_FADDR == 0u) {
        usb_bus_reset();
        return;
    }

    (void)USB_CTRL_INTRIN;
    usb_ep0_service();
#endif
    USB_CTRL_INDEX = 1u;
    if (USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY) {
        usb_receive_packet();
    }
}

static void usb_poll(void) {
    usb_service();
    if (send_cur > 0) {
        usb_flush();
    }
}

int usb_is_configured(void) {
#if defined(FLASH_BUILD)
    return usb_configured ? 1 : 0;
#else
    return (USB_CTRL_FADDR != 0u) ? 1 : 0;
#endif
}

int usb_is_connected(void) {
#if defined(FLASH_BUILD)
    return (USB_CTRL_FADDR != 0u && (usb_configured || tx_online)) ? 1 : 0;
#else
    return (USB_CTRL_FADDR != 0u) ? 1 : 0;
#endif
}

void usb_serial_init(void) {
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_USB;
    recv_size = 0;
    recv_offset = 0;
    send_cur = 0;
    tx_online = (USB_CTRL_FADDR != 0u) ? 1u : 0u;
#if defined(FLASH_BUILD)
    /* ALWAYS run the cold PHY/UPLL/MUSB-core reset at boot (2026-12-08
     * USB-dead saga): the warm path (skip when FADDR!=0) seeded
     * configured=1 from BROM-session leftovers and never reset the
     * MUSB core, leaving EP0 wedged after dirty sessions. The host
     * bus-resets on connect anyway; start clean and unconfigured. */
    usb_configured = 0u;
    tx_online = 0u;
    pending_addr = 0u;
    ep0_state = 0u;
    {
        /* Cold-boot USB PHY + UPLL + MUSB init (brom.bin @ 0x04b0, 0x1466, 0x1500) */
        UPLL_CON0 |= 1u;
        /* BROM PHY-enable (brom.bin 0x1466) only CLEARs CON4 bit15.
         * Setting bits[18:17]=3 here (old code, from a MAUI citation)
         * breaks enumeration on cold boots — verified 2026-12-08:
         * warm boots (BROM config inherited) always worked, cold
         * boots (drain) never enumerated. Match BROM exactly. */
        USB_PHY_CON4 &= ~(1u << 15);
        USB_PHY_CON0 |= (1u << 11);
        for (volatile uint32_t w = 0; w < 600000u; w++) {
        }
        USB_CTRL_RSTCTRL = 0x80u;
        USB_CTRL_RSTCTRL = 0x00u;
        USB_CTRL_FADDR = 0u;
        USB_CTRL_POWER = 0x11u; /* SWRSTENAB | SUSPENAB */
    }
    USB_CTRL_CON |= USB_CTRL_CON_DPPULLUP | USB_CTRL_CON_NULLPKT_FIX;
    USB_CTRL_INTRUSBE = USB_INTRUSB_SUSPEND | USB_INTRUSB_RESUME | USB_INTRUSB_RESET;
#else
    USB_CTRL_CON |= USB_CTRL_CON_NULLPKT_FIX;
#endif

    (void)USB_CTRL_INTROUT;
    (void)USB_CTRL_INTRIN;
    (void)USB_CTRL_INTRUSB;

    USB_CTRL_INTROUTE = USB_INTROUTE_EP1_OUT;
    USB_CTRL_INTRINE = USB_INTRINE_EP1_IN | USB_INTRINE_EP0;

    USB_CTRL_INDEX = 1u;
    USB_CTRL_EP_INMAXP = 64u;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
    USB_CTRL_EP_INCSR2 = 0u;
    USB_CTRL_EP_OUTMAXP = 64u; /* EP1 OUT enabled in both builds (host -> device) */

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
    USB_CTRL_INDEX = 1u;   /* never write the EP0 FIFO by stale INDEX (F6) */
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

/* Binary-safe raw write: no '\n' expansion, packets flushed at 64 B by
 * usb_putc_raw. For dump/probe payloads that stream non-text data. */
void usb_write_raw(const uint8_t *data, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        usb_putc_raw((char)data[i], 0);
    }
    usb_flush();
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
    /* GPT4-timeboxed (audit B6/perf #13): ~5 ms max spin. */
    uint32_t t0 = GPT4_DAT;
    while (recv_size == 0) {
        usb_poll();
        if ((uint32_t)(GPT4_DAT - t0) >= 5u * GPT4_TICKS_MS) return -1;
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

#if defined(FLASH_BUILD)
void usb_debug_dump(void) {
    USB_CTRL_INDEX = 1u;
    usb_printf("USB FADDR=%02X CFG=%u TX_ON=%u CON=%08X PWR=%02X\n",
               (uint32_t)USB_CTRL_FADDR, (uint32_t)usb_configured, (uint32_t)tx_online,
               USB_CTRL_CON, (uint32_t)USB_CTRL_POWER);
    usb_printf("USB INCSR=%02X/%02X OUTCSR=%02X CNT=%u RST=%u EP0=%u TX=%u RX=%u\n",
               (uint32_t)USB_CTRL_EP_INCSR1, (uint32_t)USB_CTRL_EP_INCSR2,
               (uint32_t)USB_CTRL_EP_OUTCSR1, (uint32_t)USB_CTRL_EP_COUNT1,
               usb_rst_cnt, usb_ep0_cnt, usb_tx_cnt, usb_rx_cnt);
#if !defined(RAM_SCHED_TEST)
    usb_printf("USBQ pend=%u ep0st=%u cur=%u rem=%d fldrop=%u/%u rxdrop=%u/%u\n",
               (uint32_t)pending_addr, (uint32_t)ep0_state,
               (uint32_t)send_cur, recv_size,
               usb_flush_drop_cnt, usb_flush_drop_bytes,
               usb_rx_drop_cnt, usb_rx_drop_bytes);
#endif
}
#endif
