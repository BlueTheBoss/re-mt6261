#include <stddef.h>
#include "hal/btif.h"
#include "hal/mt6261.h"
#include "hal/bt_patch_blob.h"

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

static uint32_t btif_rx_drained_cnt = 0u;
static uint32_t btif_rx_total_cnt = 0u;
static uint32_t bt_patch_chunks_done = 0u;
static uint32_t bt_patch_bytes_done = 0u;
static uint32_t bt_patch_acks_done = 0u;
static int bt_patch_rc_last = 0;
static uint8_t btif_last_hdr[3] = {0u, 0u, 0u};

uint32_t btif_last_header(void) {
    return ((uint32_t)btif_last_hdr[0] << 16) |
           ((uint32_t)btif_last_hdr[1] << 8) |
           (uint32_t)btif_last_hdr[2];
}

uint32_t btif_rx_drained_count(void) {
    return btif_rx_drained_cnt;
}

uint32_t btif_rx_total_count(void) {
    return btif_rx_total_cnt;
}

uint32_t btif_rx_pump(uint8_t *cap, uint32_t caplen) {
    uint32_t n = 0u;
    while ((BTIF_STA14 & BTIF_RX_AVAIL) != 0u && n < 4096u) {
        uint8_t b = (uint8_t)BTIF_DATA;
        if (cap != NULL && n < caplen) cap[n] = b;
        n++;
        btif_rx_total_cnt++;
    }
    return n;
}

int btif_try_read(uint8_t *out) {
    if (out == NULL || !btif_rx_avail()) return -1;
    *out = (uint8_t)BTIF_DATA;
    btif_rx_total_cnt++;
    return 0;
}

static void btif_delay_us(uint32_t us) {
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = us * 26u;
    while ((uint32_t)(GPT4_DAT - t0) < ticks) { }
}

void btif_init(void) {
    /* Power-cycle BT core first (stock off 0x1024F5D2 -> on 0x102BE54C /
     * 0x102EE21C / 0x1032B3B4 + prim 0x1002394C) so the on-die ARM7
     * gets a clean reset pulse even if left ungated from boot. */
    REG32(0xA0010310u) = 0x8000u;   /* CTL0_SET: gate BT ARM7 */
    btif_delay_us(5u);
    REG32(0xA0010310u) = 0x2200u;   /* CTL0_SET: gate BT 26M | BUS */
    /* TOPSM: drop PWR_RESET/PWR_REQ_EN/PWR_ON before clocks (the MT6261
     * SDK's working BT driver does exactly this; the reset bit was still
     * asserted on our boot, which kept the BT CPU down). */
    REG32(0xA0180804u) &= ~(0x00000004u | 0x00000040u | 0x00002000u);
    btif_delay_us(150u);

    /* Apply stock EFUSE trim (alice 0x1024F640) to 0xA0010214. */
    uint32_t efuse = REG32(0xA01C0108u);
    uint32_t clk214 = REG32(0xA0010214u);
    if ((efuse & (1u << 26)) != 0u) {
        clk214 |= ((efuse >> 22) & 0xFu) << 4;
    } else {
        clk214 |= 0x80u;
    }
    clk214 &= ~0x10Cu;
    clk214 |= (((efuse >> 27) & 1u) << 8) | (((efuse >> 28) & 3u) << 2);
    REG32(0xA0010214u) = clk214;

    REG32(0xA0010320u) = 0xA200u;   /* CTL0_CLR: assign, never RMW; BT 26M|BUS|ARM7 PD bits */
    REG32(0xA0180804u) |= 0x44u;    /* TOPSM BT clock enables */
    btif_delay_us(30u);
    delay_ms(1u);
    REG32(0xA0010328u) = 2u;        /* CTL2_CLR bit1: BTIF clock on */
    BTIF_CTRL = 0u;                 /* all IRQ off (stock init step 3) */
    BTIF_R48 = 1u;
    BTIF_R4C = 1u;
    BTIF_R4C = 3u;
    delay_ms(1u);
    /* Drain stale POR/BROM FIFO garbage so the first "event" is real
     * (audit round 3: hdr!=0x04 bail otherwise desyncs permanently). */
    btif_rx_drained_cnt = btif_rx_pump(NULL, 0u);
    /* IRQ left off: transport is polled (stock ends with [+4]=1
     * RXIE because its drain is interrupt-driven). */
}

void btif_set_ctrl(uint16_t val) {
    BTIF_CTRL = val;
}

int btif_tx_ready(void) {
    return (BTIF_STA14 & BTIF_TX_READY) != 0u;
}

int btif_rx_avail(void) {
    return (BTIF_STA14 & BTIF_RX_AVAIL) != 0u;
}

int btif_send(const uint8_t *buf, uint32_t len) {
    if (buf == NULL) return -2;
    uint32_t ticks = 50u * GPT4_TICKS_MS;
    for (uint32_t i = 0; i < len; i++) {
        uint32_t t0 = GPT4_DAT;
        while (!btif_tx_ready()) {
            if ((uint32_t)(GPT4_DAT - t0) >= ticks) return -1;
        }
        BTIF_DATA = buf[i];
    }
    return 0;
}

int btif_recv(uint8_t *buf, uint32_t len, uint32_t timeout_loops) {
    if (buf == NULL) return -1;
    uint32_t got = 0u;
    /* Preserve parameter unit compatibility: treat timeout_loops as ~iterations,
     * converted to a bounded GPT4 wait (2000000 loops ~ 50 ms at 260 MHz). */
    uint32_t ms = (timeout_loops + 39999u) / 40000u;
    if (ms == 0u) ms = 1u;
    if (ms > 200u) ms = 200u;
    uint32_t t0 = GPT4_DAT;
    uint32_t ticks = ms * GPT4_TICKS_MS;
    while (got < len) {
        if (btif_rx_avail()) {
            buf[got++] = (uint8_t)BTIF_DATA;
            btif_rx_total_cnt++;
        } else if ((uint32_t)(GPT4_DAT - t0) >= ticks) {
            break;
        }
    }
    return (int)got;
}

int btif_hci_send_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen) {
    if (plen > 0u && params == NULL) return -2;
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

/* Stock script table @ primary 0x10066F40: {opcode LE u16, plen u8}
 * ×11, extracted verbatim (bt_hci_script.bin). Params are consumed
 * sequentially from the 47-byte record image. */
static const uint8_t bt_script_table[33] = {
    0x1A, 0xFC, 6,  0x7F, 0xFC, 1,  0x1B, 0xFC, 1,  0x75, 0xFC, 16,
    0x76, 0xFC, 3,  0x0A, 0x0C, 1,  0x26, 0x0C, 2,  0x72, 0xFC, 1,
    0x79, 0xFC, 6,  0x7A, 0xFC, 7,  0x7D, 0xFC, 2,
};

int bt_hci_script_run(const uint8_t *params47) {
    /* Caller must supply the record PATCHED like stock (payload[0..5] =
     * platform ID + tick, HPLC §13.4); a raw zeroed record sends garbage
     * vendor commands. NVRAM LID79 plumbing pending — no in-tree caller. */
    if (params47 == NULL) return -2;
    const uint8_t *cursor = params47;
    for (uint32_t i = 0; i < 11u; i++) {
        uint16_t opcode = (uint16_t)bt_script_table[i * 3u] |
                          ((uint16_t)bt_script_table[i * 3u + 1u] << 8);
        uint8_t plen = bt_script_table[i * 3u + 2u];
        int rc = btif_hci_send_cmd(opcode, cursor, plen);
        if (rc != 0) return rc;
        cursor += plen;
    }
    return 0;
}

#define BT_PATCH_LEN    ((uint32_t)sizeof(bt_patch_blob))
#define BT_PATCH_CHUNK  240u

static int bt_patch_download_impl(int zero_first4) {
    static uint8_t chunk_buf[BT_PATCH_CHUNK + 16u] __attribute__((section(".psram_bss")));   /* hdr(9)+240 data */
    const uint8_t *src = bt_patch_blob;
    bt_patch_chunks_done = 0u;
    bt_patch_bytes_done = 0u;
    bt_patch_acks_done = 0u;
    uint32_t offset = 0u;
    uint8_t type = 0u;
    while (offset < BT_PATCH_LEN) {
        uint32_t remain = BT_PATCH_LEN - offset;
        uint32_t n = remain < BT_PATCH_CHUNK ? remain : BT_PATCH_CHUNK;
        uint8_t is_last = (offset + n >= BT_PATCH_LEN) ? 1u : 0u;
        chunk_buf[0] = 0x01u;
        chunk_buf[1] = 0xC4u;
        chunk_buf[2] = 0xFCu;
        chunk_buf[3] = (uint8_t)(n + 5u);
        chunk_buf[4] = is_last ? 2u : type;
        chunk_buf[5] = (uint8_t)n;
        chunk_buf[6] = 0u;
        chunk_buf[7] = 0u;
        chunk_buf[8] = 0u;
        for (uint32_t i = 0; i < n; i++) {
            chunk_buf[9u + i] = src[offset + i];
        }
        if (zero_first4 && type == 0u) {
            chunk_buf[9] = 0u;
            chunk_buf[10] = 0u;
            chunk_buf[11] = 0u;
            chunk_buf[12] = 0u;
        }
        int rc = btif_send(chunk_buf, n + 9u);
        bt_patch_rc_last = rc;
        if (rc != 0) return rc;
        bt_patch_chunks_done++;
        bt_patch_bytes_done += n;
        /* Flow control: wait for HCI Command Complete / event between chunks. */
        uint8_t ev = 0u, ev_buf[16];
        uint32_t ev_len = 0u;
        rc = btif_hci_recv_event(&ev, ev_buf, sizeof(ev_buf), &ev_len);
        bt_patch_rc_last = rc;
        if (rc != 0) return rc;
        bt_patch_acks_done++;
        offset += n;
        type = 1u;
    }
    return 0;
}

int bt_patch_download(void) {
    return bt_patch_download_impl(1);
}

int bt_patch_download_raw(void) {
    return bt_patch_download_impl(0);
}

uint32_t bt_patch_last_chunks(void) { return bt_patch_chunks_done; }
uint32_t bt_patch_last_bytes(void) { return bt_patch_bytes_done; }
uint32_t bt_patch_last_acks(void) { return bt_patch_acks_done; }
int bt_patch_last_rc(void) { return bt_patch_rc_last; }

/* Exact stock NVRAM LID79 (MP33_004) default bytes @ secmain 0xF03697D0. */
static const uint8_t bt_lid79_default[47] = {
    0x00u, 0x66u, 0x00u, 0x00u, 0x00u, 0x00u, 0xFFu, 0x01u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u, 0x00u,
    0x00u, 0x02u, 0x10u, 0x00u, 0x60u, 0x00u, 0x23u, 0x07u,
    0x80u, 0x00u, 0x06u, 0x03u, 0x07u, 0x03u, 0x40u, 0x1Fu,
    0x40u, 0x1Fu, 0x00u, 0x04u, 0x80u, 0x00u, 0x00u,
};

void bt_lid79_build_params(uint8_t params47[47], const uint8_t *nv_rec47,
                           uint32_t tick_word) {
    if (params47 == NULL) return;
    const uint8_t *src = (nv_rec47 != NULL) ? nv_rec47 : bt_lid79_default;
    for (uint32_t i = 0u; i < 47u; i++) params47[i] = src[i];
    /* Stock Fn@0x103054D8 patches [0..1]=0x6261 LE and [2..5]=tick (~0 if 0). */
    params47[0] = 0x61u;
    params47[1] = 0x62u;
    uint32_t tw = (tick_word != 0u) ? tick_word : 0xFFFFFFFFu;
    params47[2] = (uint8_t)(tw & 0xFFu);
    params47[3] = (uint8_t)((tw >> 8) & 0xFFu);
    params47[4] = (uint8_t)((tw >> 16) & 0xFFu);
    params47[5] = (uint8_t)((tw >> 24) & 0xFFu);
}

static void btif_drain_all(void) {
    uint32_t n = 0u;
    while (btif_rx_avail() && n < 512u) {
        (void)BTIF_DATA;
        n++;
    }
}

static void btif_drain(uint32_t n) {
    uint8_t sink[16];
    while (n > 0u) {
        uint32_t chunk = n < sizeof(sink) ? n : sizeof(sink);
        if (btif_recv(sink, chunk, BTIF_POLL_LOOPS) != (int)chunk) break;
        n -= chunk;
    }
}

int btif_hci_recv_event(uint8_t *code_out, uint8_t *buf, uint32_t cap,
                   uint32_t *len_out) {
    uint8_t hdr[3];   /* type=0x04, event code, param length */
    if (code_out == NULL || len_out == NULL || (cap > 0u && buf == NULL)) return -5;
    if (btif_recv(hdr, 3u, BTIF_POLL_LOOPS) != 3) {
        btif_drain_all();
        return -1;
    }
    btif_last_hdr[0] = hdr[0];
    btif_last_hdr[1] = hdr[1];
    btif_last_hdr[2] = hdr[2];
    if (hdr[0] != 0x04u) {
        btif_drain_all();
        return -2;
    }
    uint32_t plen = hdr[2];
    if (plen > cap) { btif_drain(plen); return -3; }   /* drain: stale payload would desync next header */
    if (plen > 0u && btif_recv(buf, plen, BTIF_POLL_LOOPS) != (int)plen) {
        btif_drain_all();
        return -4;
    }
    *code_out = hdr[1];
    *len_out = plen;
    return 0;
}
