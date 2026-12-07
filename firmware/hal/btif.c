#include "hal/btif.h"
#include "hal/mt6261.h"

/* BTIF @ 0xA00B0000 (see hal/btif.h). All registers u16.
 * DMA channels 15/16 + ring descriptors (stock §3.4) are not used
 * by this polled transport; if the FIFO requires the 0xA007 channel
 * setup to clock, btif_init() is the single place to add it after
 * the first hardware bring-up test. */

#define BTIF_BASE   0xA00B0000u
#define BTIF_DATA   REG16(BTIF_BASE + 0x00u)
#define BTIF_CTRL   REG16(BTIF_BASE + 0x04u)
#define BTIF_STA14  REG16(BTIF_BASE + 0x14u)
#define BTIF_R48    REG16(BTIF_BASE + 0x48u)
#define BTIF_R4C    REG16(BTIF_BASE + 0x4Cu)

#define BTIF_RX_AVAIL   0x0001u
#define BTIF_TX_READY   0x0040u

#define BTIF_POLL_LOOPS 2000000u

void btif_init(void) {
    /* BT clock gates first (stock clock-on Fn 0x1032B3B4 +
     * prim 0x1002394C): without these the core is unclocked and
     * every poll below burns its full timeout. */
    REG32(0xA0010320u) |= 0xA200u;    /* CTL1_CLR: BT 26M|BUS|ARM7 PD bits */
    REG32(0xA0180804u) |= 0x44u;      /* TOPSM BT clock enables */
    REG32(0xA0010328u) = 2u;          /* CTL2_CLR bit1: BTIF clock on */
    BTIF_CTRL = 0u;          /* all IRQ off (stock init step 3) */
    BTIF_R48 = 1u;
    BTIF_R4C = 1u;
    BTIF_R4C = 3u;
    /* IRQ left off: transport is polled (stock ends with [+4]=1
     * RXIE because its drain is interrupt-driven). */
}

int btif_tx_ready(void) {
    return (BTIF_STA14 & BTIF_TX_READY) != 0u;
}

int btif_rx_avail(void) {
    return (BTIF_STA14 & BTIF_RX_AVAIL) != 0u;
}

int btif_send(const uint8_t *buf, uint32_t len) {
    for (uint32_t i = 0; i < len; i++) {
        uint32_t to = BTIF_POLL_LOOPS;
        while (to-- && !btif_tx_ready()) {
        }
        if (to == 0u) return -1;
        BTIF_DATA = buf[i];
    }
    return 0;
}

int btif_recv(uint8_t *buf, uint32_t len, uint32_t timeout_loops) {
    uint32_t got = 0u;
    uint32_t to = timeout_loops;
    while (got < len && to > 0u) {
        to--;
        if (btif_rx_avail()) {
            buf[got++] = (uint8_t)BTIF_DATA;
        }
    }
    return (int)got;
}

int hci_send_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen) {
    uint8_t hdr[4];
    hdr[0] = 0x01u;
    hdr[1] = (uint8_t)(opcode & 0xFFu);
    hdr[2] = (uint8_t)(opcode >> 8);
    hdr[3] = plen;
    int rc = btif_send(hdr, 4u);
    if (rc != 0) return rc;
    if (plen > 0u) return btif_send(params, plen);
    return 0;
}

int hci_recv_event(uint8_t *code_out, uint8_t *buf, uint32_t cap,
                   uint32_t *len_out) {
    uint8_t hdr[3];   /* type=0x04, event code, param length */
    if (btif_recv(hdr, 3u, BTIF_POLL_LOOPS) != 3) return -1;
    if (hdr[0] != 0x04u) return -2;   /* not an event packet */
    uint32_t plen = hdr[2];
    if (plen > cap) return -3;
    if (plen > 0u && btif_recv(buf, plen, BTIF_POLL_LOOPS) != (int)plen) {
        return -4;
    }
    *code_out = hdr[1];
    *len_out = plen;
    return 0;
}
