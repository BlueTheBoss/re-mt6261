#ifndef HAL_BTIF_H
#define HAL_BTIF_H

#include <stdint.h>

/* MT6261 on-die Bluetooth core host interface (BTIF @ 0xA00B0000).
 * Stock driver (primary 0x10028700 init, 0x1002FFB0 RX drain,
 * 0x10030054 TX drain) is DMA/IRQ-driven with ring buffers;
 * this polled PIO transport mirrors its register programming:
 *   [+0x00] DATA (u16 per byte), [+0x04] CTRL/IRQ-enable,
 *   [+0x08] INTSTAT, [+0x14] STATUS (bit0 RX avail, bit6 TX ready),
 *   [+0x48] init=1, [+0x4C] init=1 then 3.
 * HCI is carried byte-wise: command 0x01|opcode|len|params,
 * event 0x04|code|len|params, ACL 0x02|handle|len|data.
 * Returns 0 on success, negative on timeout. */

void btif_init(void);
void btif_set_ctrl(uint16_t val);
uint32_t btif_rx_drained_count(void);   /* stale RX bytes drained at init */
uint32_t btif_rx_total_count(void);     /* cumulative RX bytes consumed */
uint32_t btif_rx_pump(uint8_t *cap, uint32_t caplen);
int btif_try_read(uint8_t *out);        /* 0 = byte read, -1 = RX empty */
uint32_t btif_last_header(void);          /* last event hdr, packed 24-bit */
int btif_tx_ready(void);
int btif_rx_avail(void);
int btif_send(const uint8_t *buf, uint32_t len);
int btif_recv(uint8_t *buf, uint32_t len, uint32_t timeout_loops);

/* Minimal HCI framing on top of the byte transport. */
int btif_hci_send_cmd(uint16_t opcode, const uint8_t *params, uint8_t plen);
int btif_hci_recv_event(uint8_t *code_out, uint8_t *buf, uint32_t cap,
                   uint32_t *len_out);

/* Stock HCI init script (primary 0x10066F40: 11 commands) — params
 * come from NVRAM record 0x4F at runtime in stock and are NOT in
 * ROM (only entry0's first 2 bytes, platform ID 0x6261, are known).
 * params47 must point to the 47-byte record image; sends all 11
 * commands in order. Returns negative on transport timeout. */
int bt_hci_script_run(const uint8_t *params47);

/* Patch download via HCI 0xFCC4 from the flash-resident patch
 * payload @ XIP 0x1007C9E6 (0x7228 bytes, 240 B chunks:
 * type 0 first (first 4 data bytes zeroed), 1 middle, 2 last).
 * Returns 0 on success. */
int bt_patch_download(void);
uint32_t bt_patch_last_chunks(void);
uint32_t bt_patch_last_bytes(void);
uint32_t bt_patch_last_acks(void);
int bt_patch_last_rc(void);
void bt_lid79_build_params(uint8_t params47[47], const uint8_t *nv_rec47,
                           uint32_t tick_word);

#endif /* HAL_BTIF_H */
