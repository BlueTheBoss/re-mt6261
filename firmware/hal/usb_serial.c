#include <stdarg.h>
#include "hal/mt6261.h"
#include "hal/usb_serial.h"

#define USB_MODE_OUT 0
#define USB_MODE_IN  1

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
#define USB_RX_RING_CAP 256u
#else
#define USB_RX_RING_CAP 64u
#endif

static uint8_t recv_ring[USB_RX_RING_CAP] __attribute__((aligned(4)));
static uint16_t rx_head = 0u;
static uint16_t rx_tail = 0u;
static uint16_t rx_count = 0u;
static uint8_t rx_skip_until_nl = 0u;
static uint8_t rx_reset_pending = 0u;
static int send_cur = 0;
static uint8_t tx_online = 0;
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
static uint32_t usb_flush_drop_cnt = 0, usb_flush_drop_bytes = 0;   /* diag: silent-loss counters (audit r3) */
static uint32_t usb_rx_drop_cnt = 0, usb_rx_drop_bytes = 0;
#endif

uint32_t gpt4_now_ms(void) {
    static uint32_t last_tick = 0u;
    static uint32_t rem_ticks = 0u;
    static uint32_t ms_accum  = 0u;
    static uint8_t  inited    = 0u;
    uint32_t cpsr = hal_irq_save();
    uint32_t now = GPT4_DAT;
    if (!inited) {
        last_tick = now;
        ms_accum  = now / GPT4_TICKS_MS;
        rem_ticks = now % GPT4_TICKS_MS;
        inited = 1u;
    } else {
        uint32_t delta = (uint32_t)(now - last_tick);
        last_tick = now;
        while (delta >= GPT4_TICKS_MS * 10000u) {
            delta -= GPT4_TICKS_MS * 10000u;
            ms_accum += 10000u;
        }
        rem_ticks += delta;
        if (rem_ticks >= GPT4_TICKS_MS) {
            uint32_t dms = rem_ticks / GPT4_TICKS_MS;
            rem_ticks -= dms * GPT4_TICKS_MS;
            ms_accum += dms;
        }
    }
    uint32_t ret = ms_accum;
    hal_irq_restore(cpsr);
    return ret;
}

static void rx_ring_reset_locked(void) {
    if (rx_count > 0u) {
        rx_reset_pending = 1u;
    }
    rx_head = 0u;
    rx_tail = 0u;
    rx_count = 0u;
    rx_skip_until_nl = 0u;
}

#if defined(FLASH_BUILD)
static uint8_t usb_configured = 0;
static uint8_t pending_addr = 0;
static uint8_t ep0_state = 0; /* 0=IDLE, 1=TX, 2=RX_LINE_CODING */
static const uint8_t *ep0_tx_ptr = 0;
static uint16_t ep0_tx_rem = 0;
static uint8_t ep0_need_zlp = 0;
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
    ep0_need_zlp = 0u;

    tx_online = 0u;
    send_cur = 0;
    rx_ring_reset_locked();
    rx_reset_pending = 1u;

    USB_CTRL_FADDR = 0u;

    /* EP0: clear any half-finished control transfer state using EP0 CSR0 bits. */
    USB_CTRL_INDEX = 0u;
    USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_SSETUPEND;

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
    if (ep0_tx_rem == 0u && !ep0_need_zlp) {
        ep0_state = 0u;
        USB_CTRL_EP_INCSR1 = USB_EP0_CSR_INPKTRDY | USB_EP0_CSR_DATAEND;
    } else {
        if (ep0_tx_rem == 0u && n < 64u) {
            ep0_need_zlp = 0u;
            ep0_state = 0u;
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_INPKTRDY | USB_EP0_CSR_DATAEND;
        } else {
            if (ep0_tx_rem == 0u) ep0_need_zlp = 0u; /* next IRQ/poll sends ZLP (n==0) */
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_INPKTRDY;
        }
    }
}

static void ep0_start_tx(const uint8_t *buf, uint16_t len, uint16_t wLength) {
    ep0_need_zlp = (len < wLength && len > 0u && (len % 64u) == 0u) ? 1u : 0u;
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
        USB_CTRL_EP_INCSR1 = 0u;
        ep0_state = 0u;
        ep0_need_zlp = 0u;
    }
    if (csr & USB_EP0_CSR_SETUPEND) {
        USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SSETUPEND;
        ep0_state = 0u;
        ep0_need_zlp = 0u;
    }
    if (pending_addr != 0u && !(csr & USB_EP0_CSR_INPKTRDY)) {
        USB_CTRL_FADDR = pending_addr;
        pending_addr = 0u;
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
    if (ep0_state == 2u && cnt != 8u) {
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
    ep0_state = 0u;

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
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
        } else if (bReq == 0x09u) { /* SET_CONFIGURATION */
            usb_configured = (uint8_t)(wVal & 0xFFu);
            rx_ring_reset_locked();
            usb_init_ep1();
            tx_online = usb_configured ? 1u : 0u;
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
            tx_online = (wVal & 1u) ? 1u : 0u;   /* DTR clear parks TX */
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
        }
    }

    USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_SENDSTALL;
}
#endif /* FLASH_BUILD */

#if defined(FLASH_BUILD)
static void usb_ep0_service(void) {
    usb_ep0_service_inner();
    USB_CTRL_INDEX = 1u;   /* restore EP1 invariant on every exit path (F6) */
}
#endif

static void usb_flush_locked(void) {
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

    /* GPT4-timeboxed wait (10 ms): clock-independent across o0..o4 */
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = 10u * GPT4_TICKS_MS;
    uint32_t guard = 200000u;
    int timed_out = 1;
    while ((uint32_t)(GPT4_DAT - t0) < ticks && guard--) {
        if (!(USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY)) {
            timed_out = 0;
            break;
        }
    }
    if (timed_out) {
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        usb_flush_drop_cnt++;
        usb_flush_drop_bytes += (uint32_t)send_cur;
#endif
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO;
        tx_online = 0u;
    } else {
#if defined(FLASH_BUILD)
        usb_tx_cnt += (uint32_t)send_cur;
#endif
    }

    usb_set_mode(1u, USB_MODE_OUT);
    send_cur = 0;
}

void usb_flush(void) {
    uint32_t cpsr = hal_irq_save();
    usb_flush_locked();
    hal_irq_restore(cpsr);
}

static void rx_rollback_partial_line_locked(void) {
    /* Discard any incomplete trailing line after the last '\n' in recv_ring */
    uint16_t keep = 0u;
    for (uint16_t i = 0u; i < rx_count; i++) {
        uint16_t idx = (uint16_t)((rx_head + i) % USB_RX_RING_CAP);
        if (recv_ring[idx] == (uint8_t)'\n') {
            keep = (uint16_t)(i + 1u);
        }
    }
    rx_count = keep;
    rx_tail = (uint16_t)((rx_head + keep) % USB_RX_RING_CAP);
    rx_skip_until_nl = 1u;
    rx_reset_pending = 1u;
}

static void usb_receive_packet(void) {
    USB_CTRL_INDEX = 1u;
    if (!(USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY)) {
        return;
    }

    uint16_t cnt = (uint16_t)(USB_CTRL_EP_COUNT1 | ((uint16_t)(USB_CTRL_EP_COUNT2 & 0x03u) << 8));
    uint16_t free_space = (uint16_t)(USB_RX_RING_CAP - rx_count);
    int can_store = (cnt <= 64u && cnt <= free_space) ? 1 : 0;

    if (!can_store) {
        for (uint16_t i = 0u; i < cnt; i++) {
            (void)REG8(USB_CTRL_EP1_FIFO_DB0);
        }
        rx_rollback_partial_line_locked();
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        usb_rx_drop_cnt++;
        usb_rx_drop_bytes += (uint32_t)cnt;
#endif
    } else {
        for (uint16_t i = 0u; i < cnt; i++) {
            uint8_t b = REG8(USB_CTRL_EP1_FIFO_DB0);
            if (rx_skip_until_nl) {
                if (b == (uint8_t)'\n') {
                    rx_skip_until_nl = 0u;
                }
                continue;
            }
            recv_ring[rx_tail] = b;
            rx_tail = (uint16_t)((rx_tail + 1u) % USB_RX_RING_CAP);
            rx_count++;
        }
        tx_online = 1u;
#if defined(FLASH_BUILD)
        usb_rx_cnt += (uint32_t)cnt;
#endif
    }

    USB_CTRL_EP_OUTCSR1 = 0u;
}

void usb_service(void) {
    uint32_t cpsr = hal_irq_save();
    uint8_t intrusb = USB_CTRL_INTRUSB;
    (void)USB_CTRL_INTROUT;

    if (intrusb & USB_INTRUSB_RESET) {
#if defined(FLASH_BUILD)
        usb_bus_reset();
        (void)USB_CTRL_INTRIN;
        hal_irq_restore(cpsr);
        return;
#else
        tx_online = 0u;
        send_cur = 0;
        rx_ring_reset_locked();
        rx_reset_pending = 1u;
        hal_irq_restore(cpsr);
        return;
#endif
    }
    if (intrusb & USB_INTRUSB_SUSPEND) {
        tx_online = 0u;
    }
    if (intrusb & USB_INTRUSB_RESUME) {
#if defined(FLASH_BUILD)
        if (usb_configured) tx_online = 1u;
#endif
    }

#if defined(FLASH_BUILD)
    if (usb_configured && USB_CTRL_FADDR == 0u) {
        usb_bus_reset();
        hal_irq_restore(cpsr);
        return;
    }

    (void)USB_CTRL_INTRIN;
    usb_ep0_service();
#endif
    USB_CTRL_INDEX = 1u;
    if (USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY) {
        usb_receive_packet();
    }
    hal_irq_restore(cpsr);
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
    if ((GPT4_CON & 1u) == 0u) GPT4_CON = 1u;
    rx_head = 0u;
    rx_tail = 0u;
    rx_count = 0u;
    rx_skip_until_nl = 0u;
    rx_reset_pending = 0u;
    send_cur = 0;
    tx_online = (USB_CTRL_FADDR != 0u) ? 1u : 0u;
#if defined(FLASH_BUILD)
    usb_configured = 0u;
    tx_online = 0u;
    pending_addr = 0u;
    ep0_state = 0u;
    ep0_need_zlp = 0u;
    {
        /* Cold-boot USB PHY + UPLL + MUSB init (brom.bin @ 0x04b0, 0x1466, 0x1500) */
        UPLL_CON0 |= 1u;
        USB_PHY_CON4 &= ~(1u << 15);
        USB_PHY_CON0 |= (1u << 11);
        uint32_t t0 = GPT4_DAT;
        uint32_t g = 1000000u;
        while ((uint32_t)(GPT4_DAT - t0) < (10u * GPT4_TICKS_MS) && g--) {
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

static void usb_putc_raw_locked(char c, int flush_now) {
    if (!tx_online || USB_CTRL_FADDR == 0u) {
        return;
    }
    USB_CTRL_INDEX = 1u;   /* never write the EP0 FIFO by stale INDEX (F6) */
    REG8(USB_CTRL_EP1_FIFO_DB0) = (uint8_t)c;
    send_cur++;
    if (flush_now || send_cur >= 64) {
        usb_flush_locked();
    }
}

void usb_putc(char c) {
    uint32_t cpsr = hal_irq_save();
    if (c == '\n') {
        usb_putc_raw_locked('\r', 0);
    }
    usb_putc_raw_locked(c, 1);
    hal_irq_restore(cpsr);
}

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
/* Binary-safe raw write: no '\n' expansion, packets flushed at 64 B,
 * with ZLP termination on exact 64-byte multiples. */
void usb_write_raw(const uint8_t *data, uint32_t len) {
    uint32_t cpsr = hal_irq_save();
    for (uint32_t i = 0; i < len; i++) {
        usb_putc_raw_locked((char)data[i], 0);
    }
    usb_flush_locked();
    if (len > 0u && (len % 64u) == 0u && tx_online && USB_CTRL_FADDR != 0u) {
        usb_set_mode(1u, USB_MODE_IN);
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_INPKTRDY;
        uint32_t t0 = GPT4_DAT;
        uint32_t guard = 200000u;
        while ((uint32_t)(GPT4_DAT - t0) < (10u * GPT4_TICKS_MS) && guard--) {
            if (!(USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY)) break;
        }
        usb_set_mode(1u, USB_MODE_OUT);
    }
    hal_irq_restore(cpsr);
}
#endif

void usb_puts(const char *s) {
    uint32_t cpsr = hal_irq_save();
    while (*s) {
        if (*s == '\n') {
            usb_putc_raw_locked('\r', 0);
        }
        usb_putc_raw_locked(*s++, 0);
    }
    usb_flush_locked();
    hal_irq_restore(cpsr);
}

int usb_available(void) {
    if (rx_count == 0u) {
        usb_poll();
    }
    return rx_count > 0u;
}

int usb_rx_take_reset(void) {
    uint32_t cpsr = hal_irq_save();
    int r = rx_reset_pending ? 1 : 0;
    rx_reset_pending = 0u;
    hal_irq_restore(cpsr);
    return r;
}

int usb_getc(void) {
    uint32_t t0 = GPT4_DAT;
    uint32_t guard = 200000u;
    while (rx_count == 0u) {
        usb_poll();
        if ((uint32_t)(GPT4_DAT - t0) >= 5u * GPT4_TICKS_MS || guard-- == 0u) return -1;
    }
    uint32_t cpsr = hal_irq_save();
    if (rx_count == 0u) {
        hal_irq_restore(cpsr);
        return -1;
    }
    uint8_t b = recv_ring[rx_head];
    rx_head = (uint16_t)((rx_head + 1u) % USB_RX_RING_CAP);
    rx_count--;
    hal_irq_restore(cpsr);
    return (int)b;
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
        usb_putc_raw_locked(pad, 0);
    }
    while (n > 0) {
        usb_putc_raw_locked(buf[--n], 0);
    }
}

void usb_printf(const char *fmt, ...) {
    uint32_t cpsr = hal_irq_save();
    va_list ap;
    va_start(ap, fmt);

    while (*fmt) {
        if (*fmt != '%') {
            if (*fmt == '\n') {
                usb_putc_raw_locked('\r', 0);
            }
            usb_putc_raw_locked(*fmt++, 0);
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
            if (width < 32) width = width * 10 + (*fmt - '0');
            fmt++;
        }
        if (width > 32) width = 32;
        switch (*fmt) {
        case 'c': {
            char c = (char)va_arg(ap, int);
            usb_putc_raw_locked(c, 0);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s) {
                if (*s == '\n') usb_putc_raw_locked('\r', 0);
                usb_putc_raw_locked(*s++, 0);
            }
            break;
        }
        case 'd': {
            int32_t v = va_arg(ap, int32_t);
            if (v < 0) {
                usb_putc_raw_locked('-', 0);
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
            usb_putc_raw_locked('%', 0);
            break;
        case '\0':
            fmt--;
            break;
        default:
            usb_putc_raw_locked('%', 0);
            usb_putc_raw_locked(*fmt, 0);
            break;
        }
        fmt++;
    }

    va_end(ap);
    usb_flush_locked();
    hal_irq_restore(cpsr);
}

#if defined(FLASH_BUILD)
void usb_debug_dump(void) {
    uint32_t cpsr = hal_irq_save();
    USB_CTRL_INDEX = 1u;
    uint8_t in1 = USB_CTRL_EP_INCSR1;
    uint8_t in2 = USB_CTRL_EP_INCSR2;
    uint8_t out1 = USB_CTRL_EP_OUTCSR1;
    uint8_t cnt1 = USB_CTRL_EP_COUNT1;
    hal_irq_restore(cpsr);
    usb_printf("USB FADDR=%02X CFG=%u TX_ON=%u CON=%08X PWR=%02X\n",
               (uint32_t)USB_CTRL_FADDR, (uint32_t)usb_configured, (uint32_t)tx_online,
               USB_CTRL_CON, (uint32_t)USB_CTRL_POWER);
    usb_printf("USB INCSR=%02X/%02X OUTCSR=%02X CNT=%u RST=%u EP0=%u TX=%u RX=%u\n",
               (uint32_t)in1, (uint32_t)in2, (uint32_t)out1, (uint32_t)cnt1,
               usb_rst_cnt, usb_ep0_cnt, usb_tx_cnt, usb_rx_cnt);
#if !defined(RAM_SCHED_TEST)
    usb_printf("USBQ pend=%u ep0st=%u cur=%u rem=%d fldrop=%u/%u rxdrop=%u/%u\n",
               (uint32_t)pending_addr, (uint32_t)ep0_state,
               (uint32_t)send_cur, (int)rx_count,
               usb_flush_drop_cnt, usb_flush_drop_bytes,
               usb_rx_drop_cnt, usb_rx_drop_bytes);
#endif
}
#endif
