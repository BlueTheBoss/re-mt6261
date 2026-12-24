#include <stddef.h>
#include <stdarg.h>
#include "hal/mt6261.h"
#include "hal/usb_serial.h"

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST) && !defined(DUMP_BUILD)
#include "hal/sd.h"
#include "hal/usb_msc.h"

static volatile uint8_t usb_function = USB_FUNCTION_CDC;
static volatile uint8_t usb_requested = USB_FUNCTION_CDC;
static volatile uint8_t usb_switching;
static volatile uint8_t msc_reset_pending;
static uint32_t usb_detached_at;

static const uint8_t msc_device[] = {
    18, 1, 0x10, 1, 0, 0, 0, 64, 0x8D, 0x0E, 0x03, 0, 1, 1, 1, 2, 3, 1
};
static const uint8_t msc_config[] = {
    9, 2, 32, 0, 1, 1, 0, 0x80, 50,
    9, 4, 0, 0, 2, 8, 6, 0x50, 0,
    7, 5, 0x81, 2, 64, 0, 0,
    7, 5, 0x01, 2, 64, 0, 0
};

void usb_set_function(uint8_t function)
{
    if (function <= USB_FUNCTION_CDC) usb_requested = function;
}
#endif

#define USB_MODE_OUT 0
#define USB_MODE_IN  1

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST) && !defined(DUMP_BUILD)
#define USB_ASYNC_TX     1
#define USB_RX_RING_CAP  512u
#define USB_TX_RING_CAP  1024u
static uint8_t recv_ring[USB_RX_RING_CAP] __attribute__((section(".psram_bss"), aligned(4)));
static uint8_t tx_ring[USB_TX_RING_CAP]   __attribute__((section(".psram_bss"), aligned(4)));
static uint16_t tx_head = 0u;
static uint16_t tx_tail = 0u;
static uint16_t tx_count = 0u;
static uint8_t  tx_pumping = 0u;
static uint8_t  tx_need_zlp = 0u;
#else
#define USB_ASYNC_TX     0
#define USB_RX_RING_CAP  64u
static uint8_t recv_ring[USB_RX_RING_CAP] __attribute__((aligned(4)));
static int send_cur = 0;
#endif

static uint16_t rx_head = 0u;
static uint16_t rx_tail = 0u;
static uint16_t rx_count = 0u;
static uint8_t  rx_skip_until_nl = 0u;
static uint8_t  rx_reset_pending = 0u;
static uint8_t  tx_online = 0u;
/* Raw RX capture state (self-update). dst/left are written by the task
 * before active is raised, then only by the endpoint handler. */
static uint8_t *rx_cap_dst = NULL;
static volatile uint32_t rx_cap_left = 0u;
static volatile uint32_t rx_cap_active = 0u;

void usb_rx_capture_begin(uint8_t *dst, uint32_t len) {
    rx_cap_dst = dst;
    rx_cap_left = len;
    rx_cap_active = (len != 0u) ? 1u : 0u;
}

uint32_t usb_rx_capture_left(void) {
    return rx_cap_left;
}

void usb_rx_capture_abort(void) {
    rx_cap_active = 0u;
    rx_cap_left = 0u;
}
#if USB_ASYNC_TX
static uint8_t  tx_stalled = 0u;
#else
#define tx_stalled 0u
#endif
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
static uint32_t usb_flush_drop_cnt = 0u, usb_flush_drop_bytes = 0u;
static uint32_t usb_rx_drop_cnt = 0u, usb_rx_drop_bytes = 0u;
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

static void tx_state_reset_locked(void) {
#if USB_ASYNC_TX
    tx_head = 0u;
    tx_tail = 0u;
    tx_count = 0u;
    tx_need_zlp = 0u;
    tx_stalled = 0u;
#else
    send_cur = 0;
#endif
}

#if defined(FLASH_BUILD)
static uint8_t usb_configured = 0u;
static uint8_t pending_addr = 0u;
static uint8_t ep0_state = 0u; /* 0=IDLE, 1=TX, 2=RX_LINE_CODING */
static const uint8_t *ep0_tx_ptr = 0;
static uint16_t ep0_tx_rem = 0u;
static uint8_t ep0_need_zlp = 0u;
static uint8_t line_coding[7] = { 0x00, 0xC2, 0x01, 0x00, 0x00, 0x00, 0x08 }; /* 115200 8N1 */
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
static uint32_t usb_rst_cnt = 0u;
static uint32_t usb_ep0_cnt = 0u;
static uint32_t usb_tx_cnt = 0u;
static uint32_t usb_rx_cnt = 0u;
#endif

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
#if USB_ASYNC_TX
static const uint8_t msc_product[] = {
    20, 0x03, 'L',0,'a',0,'v',0,'a',0,' ',0,'S',0,'D',0,' ',0,'R',0
};
/* Distinguish the storage instance from the console in host driver caches. */
static const uint8_t msc_serial[] = {
    26, 0x03, '0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'0',0,'2',0
};
#endif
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

static int usb_link_ready_locked(void) {
#if USB_ASYNC_TX
    if (usb_switching || usb_function != USB_FUNCTION_CDC) return 0;
#endif
#if defined(FLASH_BUILD)
    return (tx_online && usb_configured && USB_CTRL_FADDR != 0u) ? 1 : 0;
#else
    return (tx_online && USB_CTRL_FADDR != 0u) ? 1 : 0;
#endif
}

/* Flush both FIFOs of EP1 + EP2 cleanly (only for reset/config/clear-halt). */
static void usb_flush_ep1_in_locked(void) {
    USB_CTRL_INDEX = 1u;
    /* EP1 is a shared IN/OUT FIFO. CSR1 aliases the selected direction,
     * so select IN before touching INCSR1 or this can flush the OUT side
     * while leaving a pending IN packet/FIFO intact. */
    USB_CTRL_EP_INCSR2 |= USB_EP_INCSR2_MODE;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_CLRDATATOG;
#if USB_ASYNC_TX
    if (USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY) {
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_ABORTPKTEN | USB_EP_INCSR1_FLUSHFIFO;
        if (USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY) {
            USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_ABORTPKTEN | USB_EP_INCSR1_FLUSHFIFO;
        }
    }
    USB_CTRL_EP_INCSR1 &= (uint8_t)~USB_EP_INCSR1_ABORTPKTEN;
#else
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_ABORTPKTEN | USB_EP_INCSR1_FLUSHFIFO;
    USB_CTRL_EP_INCSR1 &= (uint8_t)~USB_EP_INCSR1_ABORTPKTEN;
#endif
}

#if defined(FLASH_BUILD)
static void usb_init_ep1(void) {
    USB_CTRL_INDEX = 1u;
    USB_CTRL_EP_INMAXP = 64u;
    usb_flush_ep1_in_locked();
    USB_CTRL_EP_INCSR2 = 0u;

    USB_CTRL_EP_OUTMAXP = 64u;
    USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_CLRDATATOG;
#if USB_ASYNC_TX
    if (USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY) {
        USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_FLUSHFIFO;
    }
    if (USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY) {
        USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_FLUSHFIFO;
    }
#else
    USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_FLUSHFIFO;
#endif
    USB_CTRL_EP_OUTCSR2 = 0u;

#if !defined(RAM_SCHED_TEST)
    USB_CTRL_INDEX = 2u;
    USB_CTRL_EP_INMAXP = 16u;
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_CLRDATATOG;
    if (USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY) {
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_ABORTPKTEN | USB_EP_INCSR1_FLUSHFIFO;
    }
    USB_CTRL_EP_INCSR1 &= (uint8_t)~USB_EP_INCSR1_ABORTPKTEN;
    USB_CTRL_EP_INCSR2 = USB_EP_INCSR2_MODE;
#endif

    usb_set_mode(1u, USB_MODE_OUT);
}

static void usb_bus_reset(void) {
#if !defined(RAM_SCHED_TEST)
    usb_rst_cnt++;
#endif
    ep0_state = 0u;
    pending_addr = 0u;
    usb_configured = 0u;
    ep0_tx_ptr = 0;
    ep0_tx_rem = 0u;
    ep0_need_zlp = 0u;

    tx_online = 0u;
    tx_state_reset_locked();
    rx_ring_reset_locked();
    rx_reset_pending = 1u;

    USB_CTRL_FADDR = 0u;

    USB_CTRL_INDEX = 0u;
    USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_SSETUPEND;

    usb_init_ep1();

#if USB_ASYNC_TX
    msc_reset_pending = 1u;
    if (!usb_switching && usb_function != USB_FUNCTION_CHARGE)
#endif
        USB_CTRL_CON |= USB_CTRL_CON_DPPULLUP | USB_CTRL_CON_NULLPKT_FIX;
    USB_CTRL_POWER = 0x10u; /* SWRSTENAB (avoid autonomous SUSPEND during boot) */
    USB_CTRL_INTRUSBE = USB_INTRUSB_SUSPEND | USB_INTRUSB_RESUME | USB_INTRUSB_RESET;
    USB_CTRL_INDEX = 1u;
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
            if (ep0_tx_rem == 0u) ep0_need_zlp = 0u;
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
#if USB_ASYNC_TX
    uint16_t wIdx = (uint16_t)req[4] | ((uint16_t)req[5] << 8);
#endif
    uint16_t wLen = (uint16_t)req[6] | ((uint16_t)req[7] << 8);
#if !defined(RAM_SCHED_TEST)
    usb_ep0_cnt++;
#endif

    if ((bmReq & 0x60u) == 0x00u) {
        /* Standard Requests */
        if (bReq == 0x06u) { /* GET_DESCRIPTOR */
            uint8_t dtype = (uint8_t)(wVal >> 8);
            uint8_t didx  = (uint8_t)(wVal & 0xFFu);
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY;
            if (dtype == 0x01u) {
#if USB_ASYNC_TX
                if (usb_function == USB_FUNCTION_STORAGE) ep0_start_tx(msc_device, sizeof(msc_device), wLen);
                else
#endif
                    ep0_start_tx(dev_desc, sizeof(dev_desc), wLen);
                return;
            } else if (dtype == 0x02u) {
#if USB_ASYNC_TX
                if (usb_function == USB_FUNCTION_STORAGE) ep0_start_tx(msc_config, sizeof(msc_config), wLen);
                else
#endif
                    ep0_start_tx(cfg_desc, sizeof(cfg_desc), wLen);
                return;
            } else if (dtype == 0x03u) {
#if USB_ASYNC_TX
                if (usb_function == USB_FUNCTION_STORAGE) {
                    if (didx == 2u) { ep0_start_tx(msc_product, sizeof(msc_product), wLen); return; }
                    if (didx == 3u) { ep0_start_tx(msc_serial, sizeof(msc_serial), wLen); return; }
                }
#endif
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
            tx_state_reset_locked();
            usb_init_ep1();
#if USB_ASYNC_TX
            msc_reset_pending = 1u;
#endif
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
#if USB_ASYNC_TX
        } else if (bReq == 0x01u && (bmReq & 0x1Fu) == 0x02u && wVal == 0u) {
            /* CLEAR_FEATURE(ENDPOINT_HALT) */
            if ((wIdx & 0xFFu) == 0x81u) {
                usb_flush_ep1_in_locked();
                usb_set_mode(1u, USB_MODE_OUT);
                tx_stalled = 0u;
            } else if ((wIdx & 0xFFu) == 0x01u) {
                USB_CTRL_INDEX = 1u;
                USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_CLRDATATOG;
                if (USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY) {
                    USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_FLUSHFIFO;
                }
            } else if ((wIdx & 0xFFu) == 0x82u) {
                USB_CTRL_INDEX = 2u;
                USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_CLRDATATOG;
            }
            USB_CTRL_INDEX = 0u;
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
#endif
        } else if (bReq == 0x0Bu || bReq == 0x01u || bReq == 0x03u) {
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
        }
    } else if ((bmReq & 0x60u) == 0x20u) {
#if USB_ASYNC_TX
        if (usb_function == USB_FUNCTION_STORAGE) {
            static const uint8_t max_lun = 0u;
            if (bmReq == 0xA1u && bReq == 0xFEu && wVal == 0u && wIdx == 0u && wLen == 1u) {
                USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY;
                ep0_start_tx(&max_lun, 1u, wLen);
                return;
            }
            if (bmReq == 0x21u && bReq == 0xFFu && wVal == 0u && wIdx == 0u && wLen == 0u) {
                msc_reset_pending = 1u;
                usb_init_ep1();
                USB_CTRL_INDEX = 0u;
                USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
                return;
            }
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_SENDSTALL;
            return;
        }
#endif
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
            tx_online = (wVal & 1u) ? (usb_configured ? 1u : 0u) : 0u;
#if USB_ASYNC_TX
            if (tx_online) {
                tx_stalled = 0u;
            }
#endif
            USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_DATAEND;
            return;
        }
    }

    USB_CTRL_EP_INCSR1 = USB_EP0_CSR_SOUTPKTRDY | USB_EP0_CSR_SENDSTALL;
}

static void usb_ep0_service(void) {
    usb_ep0_service_inner();
    USB_CTRL_INDEX = 1u;
}
#endif /* FLASH_BUILD */

static void rx_rollback_partial_line_locked(void) {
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

static void usb_receive_packet_locked(void) {
    USB_CTRL_INDEX = 1u;
    if (!(USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY)) {
        return;
    }

    uint16_t cnt = (uint16_t)(USB_CTRL_EP_COUNT1 | ((uint16_t)(USB_CTRL_EP_COUNT2 & 0x03u) << 8));

    if (rx_cap_active) {
        /* Raw capture: consume the packet straight into the staging
         * buffer; extra bytes beyond the requested length are dropped. */
        uint32_t left = rx_cap_left;
        uint8_t *dstp = rx_cap_dst;
        for (uint16_t i = 0u; i < cnt; i++) {
            uint8_t b = REG8(USB_CTRL_EP1_FIFO_DB0);
            if ((uint32_t)i < left) {
                dstp[i] = b;
            }
        }
        uint32_t used = ((uint32_t)cnt < left) ? (uint32_t)cnt : left;
        rx_cap_dst = dstp + used;
        rx_cap_left = left - used;
        if (rx_cap_left == 0u) {
            rx_cap_active = 0u;
        }
        tx_online = 1u;
#if USB_ASYNC_TX
        tx_stalled = 0u;
#endif
        USB_CTRL_EP_OUTCSR1 = 0u;
        return;
    }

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
        /* Receiving OUT data confirms host terminal activity even without DTR. */
        tx_online = 1u;
#if USB_ASYNC_TX
        tx_stalled = 0u;
#endif
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
        usb_rx_cnt += (uint32_t)cnt;
#endif
    }

    USB_CTRL_EP_OUTCSR1 = 0u;
}

static int usb_service_core_locked(void) {
    uint8_t intrusb = USB_CTRL_INTRUSB;
    (void)USB_CTRL_INTROUT;

    if (intrusb & USB_INTRUSB_RESET) {
#if defined(FLASH_BUILD)
        usb_bus_reset();
        (void)USB_CTRL_INTRIN;
        return 1;
#else
        tx_online = 0u;
        tx_state_reset_locked();
        rx_ring_reset_locked();
        rx_reset_pending = 1u;
        return 1;
#endif
    }
    if (intrusb & USB_INTRUSB_SUSPEND) {
        tx_online = 0u;
    }
    if (intrusb & USB_INTRUSB_RESUME) {
#if defined(FLASH_BUILD)
        if (usb_configured) {
            tx_online = 1u;
#if USB_ASYNC_TX
            tx_stalled = 0u;
#endif
        }
#else
        if (USB_CTRL_FADDR != 0u) {
            tx_online = 1u;
        }
#endif
    }

#if defined(FLASH_BUILD)
    if (usb_configured && USB_CTRL_FADDR == 0u) {
        usb_bus_reset();
        return 1;
    }

    (void)USB_CTRL_INTRIN;
    usb_ep0_service();
#endif

    USB_CTRL_INDEX = 1u;
#if USB_ASYNC_TX
    if (usb_function != USB_FUNCTION_CDC || usb_switching) return 0;
    for (uint8_t k = 0u; k < 8u; k++) {
        if (!(USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY)) {
            break;
        }
        if ((uint16_t)(USB_RX_RING_CAP - rx_count) < 64u && k > 0u) {
            break;
        }
        usb_receive_packet_locked();
    }
#else
    if (USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY) {
        usb_receive_packet_locked();
    }
#endif
    return 0;
}

#if USB_ASYNC_TX
/* Non-blocking single-packet pump into EP1 IN FIFO. Caller holds IRQs disabled.
 * Returns 1 if a packet (or ZLP) was launched, 0 if HW busy, offline, or idle. */
static int usb_tx_kick_nb_locked(void) {
    if (!usb_link_ready_locked()) {
        tx_head = 0u;
        tx_tail = 0u;
        tx_count = 0u;
        tx_need_zlp = 0u;
        return 0;
    }

    USB_CTRL_INDEX = 1u;
    if (USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY) {
        return 0;
    }
    tx_stalled = 0u;

    if (tx_count == 0u) {
        if (tx_need_zlp) {
            usb_set_mode(1u, USB_MODE_IN);
            USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_INPKTRDY;
            usb_set_mode(1u, USB_MODE_OUT);
            tx_need_zlp = 0u;
            return 1;
        }
        return 0;
    }

    uint16_t n = (tx_count > 64u) ? 64u : tx_count;
    usb_set_mode(1u, USB_MODE_IN);
    for (uint16_t i = 0u; i < n; i++) {
        REG8(USB_CTRL_EP1_FIFO_DB0) = tx_ring[tx_head];
        tx_head = (uint16_t)((tx_head + 1u) % USB_TX_RING_CAP);
    }
    tx_count = (uint16_t)(tx_count - n);
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_INPKTRDY;
    usb_set_mode(1u, USB_MODE_OUT);
    usb_tx_cnt += (uint32_t)n;
    tx_need_zlp = (n == 64u && tx_count == 0u) ? 1u : 0u;
    return 1;
}

static void usb_tx_ring_push_byte_locked(uint8_t b) {
    if (!usb_link_ready_locked()) {
        return;
    }
    if (tx_count >= USB_TX_RING_CAP) {
        usb_flush_drop_cnt++;
        usb_flush_drop_bytes++;
        return;
    }
    tx_ring[tx_tail] = b;
    tx_tail = (uint16_t)((tx_tail + 1u) % USB_TX_RING_CAP);
    tx_count++;
}

/* Wait (with IRQs enabled!) for TX ring space or drain completion. */
static void usb_tx_drain_wait(uint16_t target_free, uint32_t max_wait_ms) {
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = max_wait_ms * GPT4_TICKS_MS;
    uint32_t guard = 500000u;

    for (;;) {
        uint32_t cpsr = hal_irq_save();
        if (!usb_link_ready_locked()) {
            hal_irq_restore(cpsr);
            return;
        }
        if (target_free > 0u) {
            if ((uint16_t)(USB_TX_RING_CAP - tx_count) >= target_free) {
                hal_irq_restore(cpsr);
                return;
            }
        } else {
            USB_CTRL_INDEX = 1u;
            if (tx_count == 0u && !tx_need_zlp &&
                !(USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY)) {
                tx_stalled = 0u;
                hal_irq_restore(cpsr);
                return;
            }
        }

        if (!tx_pumping) {
            tx_pumping = 1u;
            (void)usb_service_core_locked();
            if (usb_tx_kick_nb_locked()) {
                t0 = GPT4_DAT; /* reset stall clock on forward progress */
            }
            tx_pumping = 0u;
        }
        hal_irq_restore(cpsr);

        if ((uint32_t)(GPT4_DAT - t0) >= ticks || guard-- == 0u) {
            uint32_t c2 = hal_irq_save();
            tx_stalled = 1u;
            hal_irq_restore(c2);
            return;
        }
    }
}

void usb_service(void) {
    uint32_t cpsr = hal_irq_save();
    if (usb_service_core_locked()) {
        hal_irq_restore(cpsr);
        return;
    }
    if (!tx_pumping) {
        tx_pumping = 1u;
        for (uint8_t i = 0u; i < 8u; i++) {
            if (!usb_tx_kick_nb_locked()) {
                break;
            }
        }
        tx_pumping = 0u;
    }
    hal_irq_restore(cpsr);
}

int usb_storage_active(void) { return usb_function == USB_FUNCTION_STORAGE; }

void usb_storage_poll(void)
{
    unsigned out_size = 0u;
    uint8_t packet[64];
    uint32_t cpsr = hal_irq_save();
    if (usb_requested != usb_function) {
        if (usb_requested == USB_FUNCTION_STORAGE && sd_export_begin() != 0) {
            hal_irq_restore(cpsr);
            return;
        }
        USB_CTRL_CON &= ~USB_CTRL_CON_DPPULLUP;
        if (usb_function == USB_FUNCTION_STORAGE) sd_export_end();
        usb_function = usb_requested;
        usb_switching = 1u;
        usb_detached_at = GPT4_DAT;
        USB_CTRL_INTROUTE = 0u;
        USB_CTRL_INTRINE = USB_INTRINE_EP0;
        USB_CTRL_INDEX = 1u;
        USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_FLUSHFIFO | USB_EP_INCSR1_CLRDATATOG;
        USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_FLUSHFIFO | USB_EP_OUTCSR1_CLRDATATOG;
        usb_bus_reset();
    }
    if (usb_switching &&
        (uint32_t)(GPT4_DAT - usb_detached_at) >= 250u * GPT4_TICKS_MS) {
        usb_switching = 0u;
        USB_CTRL_INTROUTE = 0u;
        USB_CTRL_INTRINE = USB_INTRINE_EP0;
        if (usb_function != USB_FUNCTION_CHARGE) {
            usb_init_ep1();
        }
        if (usb_function == USB_FUNCTION_CDC) {
            USB_CTRL_INTROUTE = USB_INTROUTE_EP1_OUT;
            USB_CTRL_INTRINE = USB_INTRINE_EP1_IN | USB_INTRINE_EP0;
        }
        if (usb_function != USB_FUNCTION_CHARGE) USB_CTRL_CON |= USB_CTRL_CON_DPPULLUP;
    }
    if (usb_switching || usb_function != USB_FUNCTION_STORAGE || !usb_configured) {
        hal_irq_restore(cpsr);
        return;
    }

    if (msc_reset_pending) {
        msc_reset_pending = 0u;
        usb_msc_reset();
    }
    USB_CTRL_INDEX = 1u;
    if (USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY) {
        hal_irq_restore(cpsr);
        return;
    }
    int had_out = (USB_CTRL_EP_OUTCSR1 & USB_EP_OUTCSR1_RXPKTRDY) != 0u;
    if (had_out) {
        out_size = USB_CTRL_EP_COUNT1 | ((unsigned)(USB_CTRL_EP_COUNT2 & 3u) << 8);
        for (unsigned i = 0; i < out_size; i++) {
            uint8_t byte = REG8(USB_CTRL_EP1_FIFO_DB0);
            if (i < sizeof(packet)) packet[i] = byte;
        }
        USB_CTRL_EP_OUTCSR1 = 0u;
    }
    hal_irq_restore(cpsr);

    /* This poll runs in task/superloop context. SD I/O must leave IRQs
     * enabled so EP0 and scheduler ticks are serviced during a read. */
    int bad_out = had_out && usb_msc_out(packet, out_size) < 0;
    int size = bad_out ? -1 : usb_msc_in(packet);
    cpsr = hal_irq_save();
    if (!msc_reset_pending && usb_configured) {
        USB_CTRL_INDEX = 1u;
        if (bad_out) {
            USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_SENDSTALL;
            USB_CTRL_EP_OUTCSR1 = USB_EP_OUTCSR1_SENDSTALL;
        } else if (size >= 0) {
            usb_set_mode(1u, USB_MODE_IN);
            for (int i = 0; i < size; i++) REG8(USB_CTRL_EP1_FIFO_DB0) = packet[i];
            USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_INPKTRDY;
            usb_set_mode(1u, USB_MODE_OUT);
        }
    }
    hal_irq_restore(cpsr);
}

void usb_flush(void) {
    uint32_t cpsr = hal_irq_save();
    int ready = usb_link_ready_locked();
    uint32_t wait_ms = tx_stalled ? 2u : 25u;
    if (ready && !tx_pumping) {
        tx_pumping = 1u;
        (void)usb_tx_kick_nb_locked();
        tx_pumping = 0u;
    }
    hal_irq_restore(cpsr);
    if (ready) {
        usb_tx_drain_wait(0u, wait_ms);
    }
}

static void usb_tx_emit_chunk_start(uint32_t need_bytes) {
    uint32_t cpsr = hal_irq_save();
    int need_wait = (usb_link_ready_locked() &&
                     !tx_pumping &&
                     (uint16_t)(USB_TX_RING_CAP - tx_count) < need_bytes) ? 1 : 0;
    uint32_t wait_ms = tx_stalled ? 1u : 20u;
    hal_irq_restore(cpsr);
    if (need_wait) {
        usb_tx_drain_wait((uint16_t)need_bytes, wait_ms);
    }
}

void usb_putc(char c) {
    usb_tx_emit_chunk_start(2u);
    uint32_t cpsr = hal_irq_save();
    if (c == '\n') {
        usb_tx_ring_push_byte_locked((uint8_t)'\r');
    }
    usb_tx_ring_push_byte_locked((uint8_t)c);
    if (!tx_pumping) {
        tx_pumping = 1u;
        (void)usb_tx_kick_nb_locked();
        tx_pumping = 0u;
    }
    hal_irq_restore(cpsr);
}

void usb_write_raw(const uint8_t *data, uint32_t len) {
    uint32_t pos = 0u;
    while (pos < len) {
        uint32_t chunk = len - pos;
        if (chunk > 256u) chunk = 256u;
        usb_tx_emit_chunk_start(chunk);
        uint32_t cpsr = hal_irq_save();
        if (!usb_link_ready_locked()) {
            hal_irq_restore(cpsr);
            return;
        }
        for (uint32_t i = 0u; i < chunk; i++) {
            usb_tx_ring_push_byte_locked(data[pos + i]);
        }
        if (!tx_pumping) {
            tx_pumping = 1u;
            (void)usb_tx_kick_nb_locked();
            tx_pumping = 0u;
        }
        hal_irq_restore(cpsr);
        pos += chunk;
    }
    usb_flush();
}

void usb_puts(const char *s) {
    while (*s) {
        usb_tx_emit_chunk_start(64u);
        uint32_t cpsr = hal_irq_save();
        if (!usb_link_ready_locked()) {
            hal_irq_restore(cpsr);
            return;
        }
        uint16_t free_sp = (uint16_t)(USB_TX_RING_CAP - tx_count);
        while (*s && free_sp >= 2u) {
            if (*s == '\n') {
                usb_tx_ring_push_byte_locked((uint8_t)'\r');
                free_sp--;
            }
            usb_tx_ring_push_byte_locked((uint8_t)*s++);
            free_sp--;
        }
        if (free_sp < 2u && *s) {
            /* Force drop/advance if stalled and caller still has bytes */
            usb_tx_ring_push_byte_locked((uint8_t)*s++);
        }
        if (!tx_pumping) {
            tx_pumping = 1u;
            (void)usb_tx_kick_nb_locked();
            tx_pumping = 0u;
        }
        hal_irq_restore(cpsr);
    }
}

static void print_uint_ring_locked(uint32_t val, uint32_t base, int width, char pad, int upper) {
    char buf[16];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    do {
        buf[n++] = digits[val % base];
        val /= base;
    } while (val != 0u && n < (int)sizeof(buf));

    for (int i = n; i < width; i++) {
        usb_tx_ring_push_byte_locked((uint8_t)pad);
    }
    while (n > 0) {
        usb_tx_ring_push_byte_locked((uint8_t)buf[--n]);
    }
}

void usb_printf(const char *fmt, ...) {
    usb_tx_emit_chunk_start(192u);
    uint32_t cpsr = hal_irq_save();
    if (!usb_link_ready_locked()) {
        hal_irq_restore(cpsr);
        return;
    }

    va_list ap;
    va_start(ap, fmt);

    while (*fmt) {
        if (*fmt != '%') {
            if (*fmt == '\n') {
                usb_tx_ring_push_byte_locked((uint8_t)'\r');
            }
            usb_tx_ring_push_byte_locked((uint8_t)*fmt++);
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
            usb_tx_ring_push_byte_locked((uint8_t)c);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s) {
                if (tx_count >= USB_TX_RING_CAP) {
                    hal_irq_restore(cpsr);
                    usb_tx_emit_chunk_start(128u);
                    cpsr = hal_irq_save();
                }
                if (*s == '\n') usb_tx_ring_push_byte_locked((uint8_t)'\r');
                usb_tx_ring_push_byte_locked((uint8_t)*s++);
            }
            break;
        }
        case 'd': {
            int32_t v = va_arg(ap, int32_t);
            if (v < 0) {
                usb_tx_ring_push_byte_locked((uint8_t)'-');
                print_uint_ring_locked((uint32_t)(-(v + 1)) + 1u, 10u,
                                       width > 0 ? width - 1 : 0, pad, 0);
            } else {
                print_uint_ring_locked((uint32_t)v, 10u, width, pad, 0);
            }
            break;
        }
        case 'u':
            print_uint_ring_locked(va_arg(ap, uint32_t), 10u, width, pad, 0);
            break;
        case 'x':
            print_uint_ring_locked(va_arg(ap, uint32_t), 16u, width, pad, 0);
            break;
        case 'X':
            print_uint_ring_locked(va_arg(ap, uint32_t), 16u, width, pad, 1);
            break;
        case '%':
            usb_tx_ring_push_byte_locked((uint8_t)'%');
            break;
        case '\0':
            fmt--;
            break;
        default:
            usb_tx_ring_push_byte_locked((uint8_t)'%');
            usb_tx_ring_push_byte_locked((uint8_t)*fmt);
            break;
        }
        fmt++;
    }

    va_end(ap);
    if (!tx_pumping) {
        tx_pumping = 1u;
        (void)usb_tx_kick_nb_locked();
        tx_pumping = 0u;
    }
    hal_irq_restore(cpsr);
}

#else /* !USB_ASYNC_TX: fw_ram / fw_ram_sched / fw_dump (zero extra SRAM) */

static int usb_wait_in_idle_unlocked(uint32_t max_ms) {
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = max_ms * GPT4_TICKS_MS;
    while ((uint32_t)(GPT4_DAT - t0) < ticks) {
        uint32_t cpsr = hal_irq_save();
        int ready = usb_link_ready_locked();
        USB_CTRL_INDEX = 1u;
        uint8_t csr1 = USB_CTRL_EP_INCSR1;
        hal_irq_restore(cpsr);
        if (!ready) return 0;
        if (!(csr1 & USB_EP_INCSR1_INPKTRDY)) return 1;
    }
    return 0;
}

static void usb_flush_direct_locked(void) {
    if (send_cur == 0) {
        return;
    }
    if (!usb_link_ready_locked()) {
        send_cur = 0;
        return;
    }
    usb_set_mode(1u, USB_MODE_IN);
    USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_INPKTRDY;
    usb_set_mode(1u, USB_MODE_OUT);
#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
    usb_tx_cnt += (uint32_t)send_cur;
#endif
    send_cur = 0;
}

static void usb_putc_direct_locked(char c, int flush_now) {
    if (!usb_link_ready_locked()) {
        send_cur = 0;
        return;
    }
    if (send_cur == 0) {
        USB_CTRL_INDEX = 1u;
        uint32_t t0 = GPT4_DAT;
        while ((USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY) &&
               (uint32_t)(GPT4_DAT - t0) < (5u * GPT4_TICKS_MS)) {
        }
        if (USB_CTRL_EP_INCSR1 & USB_EP_INCSR1_INPKTRDY) {
            return;
        }
    }
    usb_set_mode(1u, USB_MODE_IN);
    REG8(USB_CTRL_EP1_FIFO_DB0) = (uint8_t)c;
    send_cur++;
    if (flush_now || send_cur >= 64) {
        usb_flush_direct_locked();
    }
}

void usb_service(void) {
    uint32_t cpsr = hal_irq_save();
    (void)usb_service_core_locked();
    hal_irq_restore(cpsr);
}

void usb_flush(void) {
    uint32_t cpsr = hal_irq_save();
    usb_flush_direct_locked();
    hal_irq_restore(cpsr);
    (void)usb_wait_in_idle_unlocked(10u);
}

void usb_putc(char c) {
    (void)usb_wait_in_idle_unlocked(5u);
    uint32_t cpsr = hal_irq_save();
    if (c == '\n') {
        usb_putc_direct_locked('\r', 0);
    }
    usb_putc_direct_locked(c, 1);
    hal_irq_restore(cpsr);
}

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
void usb_write_raw(const uint8_t *data, uint32_t len) {
    uint32_t cpsr = hal_irq_save();
    for (uint32_t i = 0u; i < len; i++) {
        usb_putc_direct_locked((char)data[i], 0);
    }
    usb_flush_direct_locked();
    if (len > 0u && (len % 64u) == 0u && usb_link_ready_locked()) {
        hal_irq_restore(cpsr);
        (void)usb_wait_in_idle_unlocked(10u);
        cpsr = hal_irq_save();
        if (usb_link_ready_locked()) {
            usb_set_mode(1u, USB_MODE_IN);
            USB_CTRL_EP_INCSR1 = USB_EP_INCSR1_INPKTRDY;
            usb_set_mode(1u, USB_MODE_OUT);
        }
    }
    hal_irq_restore(cpsr);
}
#endif

void usb_puts(const char *s) {
    (void)usb_wait_in_idle_unlocked(5u);
    uint32_t cpsr = hal_irq_save();
    while (*s) {
        if (*s == '\n') {
            usb_putc_direct_locked('\r', 0);
        }
        usb_putc_direct_locked(*s++, 0);
    }
    usb_flush_direct_locked();
    hal_irq_restore(cpsr);
}

static void print_uint_direct(uint32_t val, uint32_t base, int width, char pad, int upper) {
    char buf[16];
    const char *digits = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    int n = 0;
    do {
        buf[n++] = digits[val % base];
        val /= base;
    } while (val != 0u && n < (int)sizeof(buf));

    for (int i = n; i < width; i++) {
        usb_putc_direct_locked(pad, 0);
    }
    while (n > 0) {
        usb_putc_direct_locked(buf[--n], 0);
    }
}

void usb_printf(const char *fmt, ...) {
    (void)usb_wait_in_idle_unlocked(5u);
    uint32_t cpsr = hal_irq_save();
    va_list ap;
    va_start(ap, fmt);

    while (*fmt) {
        if (*fmt != '%') {
            if (*fmt == '\n') {
                usb_putc_direct_locked('\r', 0);
            }
            usb_putc_direct_locked(*fmt++, 0);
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
            usb_putc_direct_locked(c, 0);
            break;
        }
        case 's': {
            const char *s = va_arg(ap, const char *);
            if (!s) s = "(null)";
            while (*s) {
                if (*s == '\n') usb_putc_direct_locked('\r', 0);
                usb_putc_direct_locked(*s++, 0);
            }
            break;
        }
        case 'd': {
            int32_t v = va_arg(ap, int32_t);
            if (v < 0) {
                usb_putc_direct_locked('-', 0);
                print_uint_direct((uint32_t)(-(v + 1)) + 1u, 10u,
                                  width > 0 ? width - 1 : 0, pad, 0);
            } else {
                print_uint_direct((uint32_t)v, 10u, width, pad, 0);
            }
            break;
        }
        case 'u':
            print_uint_direct(va_arg(ap, uint32_t), 10u, width, pad, 0);
            break;
        case 'x':
            print_uint_direct(va_arg(ap, uint32_t), 16u, width, pad, 0);
            break;
        case 'X':
            print_uint_direct(va_arg(ap, uint32_t), 16u, width, pad, 1);
            break;
        case '%':
            usb_putc_direct_locked('%', 0);
            break;
        case '\0':
            fmt--;
            break;
        default:
            usb_putc_direct_locked('%', 0);
            usb_putc_direct_locked(*fmt, 0);
            break;
        }
        fmt++;
    }

    va_end(ap);
    usb_flush_direct_locked();
    hal_irq_restore(cpsr);
}
#endif /* USB_ASYNC_TX */

static void usb_poll(void) {
    usb_service();
#if !USB_ASYNC_TX
    if (send_cur > 0) {
        usb_flush();
    }
#endif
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
#if USB_ASYNC_TX
    /* recv_ring/tx_ring live in .psram_bss (0x00080000); ensure PSRAM is mapped
     * before any early usb_service() touches the rings. */
    if ((EMI_REMAP & 3u) != 3u) {
        EMI_REMAP = (uint16_t)((EMI_REMAP & ~3u) | 3u);
    }
#endif
    CLKGATE_CTL1_CLR = CLKGATE_CTL1_USB;
    if ((GPT4_CON & 1u) == 0u) GPT4_CON = 1u;
    rx_head = 0u;
    rx_tail = 0u;
    rx_count = 0u;
    rx_skip_until_nl = 0u;
    rx_reset_pending = 0u;
#if USB_ASYNC_TX
    tx_pumping = 0u;
#endif
    tx_state_reset_locked();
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
        USB_CTRL_POWER = 0x10u; /* SWRSTENAB */
    }
    (void)USB_CTRL_INTROUT;
    (void)USB_CTRL_INTRIN;
    (void)USB_CTRL_INTRUSB;

    USB_CTRL_INTROUTE = USB_INTROUTE_EP1_OUT;
    USB_CTRL_INTRINE = USB_INTRINE_EP1_IN | USB_INTRINE_EP0;
    usb_init_ep1();

    USB_CTRL_CON |= USB_CTRL_CON_DPPULLUP | USB_CTRL_CON_NULLPKT_FIX;
    USB_CTRL_INTRUSBE = USB_INTRUSB_SUSPEND | USB_INTRUSB_RESUME | USB_INTRUSB_RESET;
#else
    USB_CTRL_CON |= USB_CTRL_CON_NULLPKT_FIX;
    (void)USB_CTRL_INTROUT;
    (void)USB_CTRL_INTRIN;
    (void)USB_CTRL_INTRUSB;

    USB_CTRL_INTROUTE = USB_INTROUTE_EP1_OUT;
    USB_CTRL_INTRINE = USB_INTRINE_EP1_IN | USB_INTRINE_EP0;

    USB_CTRL_INDEX = 1u;
    USB_CTRL_EP_INMAXP = 64u;
    usb_flush_ep1_in_locked();
    USB_CTRL_EP_INCSR2 = 0u;
    USB_CTRL_EP_OUTMAXP = 64u;

    usb_set_mode(1u, USB_MODE_OUT);
#endif
    usb_poll();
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

#if defined(FLASH_BUILD) && !defined(RAM_SCHED_TEST)
void usb_debug_dump(void) {
    uint32_t cpsr = hal_irq_save();
    USB_CTRL_INDEX = 1u;
    uint8_t in1 = USB_CTRL_EP_INCSR1;
    uint8_t in2 = USB_CTRL_EP_INCSR2;
    uint8_t out1 = USB_CTRL_EP_OUTCSR1;
    uint8_t cnt1 = USB_CTRL_EP_COUNT1;
    hal_irq_restore(cpsr);
    usb_printf("USB FADDR=%02X CFG=%u TX_ON=%u STALL=%u CON=%08X PWR=%02X\n",
               (uint32_t)USB_CTRL_FADDR, (uint32_t)usb_configured,
               (uint32_t)tx_online, (uint32_t)tx_stalled,
               USB_CTRL_CON, (uint32_t)USB_CTRL_POWER);
    usb_printf("USB INCSR=%02X/%02X OUTCSR=%02X CNT=%u RST=%u EP0=%u TX=%u RX=%u\n",
               (uint32_t)in1, (uint32_t)in2, (uint32_t)out1, (uint32_t)cnt1,
               usb_rst_cnt, usb_ep0_cnt, usb_tx_cnt, usb_rx_cnt);
#if !defined(RAM_SCHED_TEST)
#if USB_ASYNC_TX
    usb_printf("USBQ pend=%u ep0st=%u txq=%u rxq=%u fldrop=%u/%u rxdrop=%u/%u\n",
               (uint32_t)pending_addr, (uint32_t)ep0_state,
               (uint32_t)tx_count, (uint32_t)rx_count,
               usb_flush_drop_cnt, usb_flush_drop_bytes,
               usb_rx_drop_cnt, usb_rx_drop_bytes);
#else
    usb_printf("USBQ pend=%u ep0st=%u cur=%u rxq=%u fldrop=%u/%u rxdrop=%u/%u\n",
               (uint32_t)pending_addr, (uint32_t)ep0_state,
               (uint32_t)send_cur, (uint32_t)rx_count,
               usb_flush_drop_cnt, usb_flush_drop_bytes,
               usb_rx_drop_cnt, usb_rx_drop_bytes);
#endif
#endif
}
#endif
