/*
 * HCI transport for the MT6261 on-die BT core (BTIF @ 0xA00B0000).
 *
 * The controller emits H4-shaped packets: type byte first, then the
 * HCI header and payload. TX is a byte-wise polled FIFO write; RX is
 * drained from the BTstack run loop via a polled data source, so no
 * interrupt context ever touches the stack.
 */
#include <stddef.h>

#include "btstack_config.h"
#include "hci_transport_btif.h"
#include "bluetooth.h"
#include "hci.h"
#include "hci_transport.h"
#include "btstack_run_loop.h"
#include "btstack_debug.h"
#include "hal/btif.h"

#ifdef FLASH_BUILD
#define BT_PSRAM_BSS __attribute__((section(".psram_bss"), aligned(4)))
#else
#define BT_PSRAM_BSS
#endif

/* Incoming packet buffer: type byte + the largest HCI packet the HCI
 * layer is configured for. Placed in PSRAM (NOLOAD); it needs no init. */
static uint8_t btif_rx_buf[1 + HCI_INCOMING_PACKET_BUFFER_SIZE] BT_PSRAM_BSS;

typedef enum {
    RX_W4_TYPE,
    RX_W4_HEADER,
    RX_W4_PAYLOAD,
} rx_state_t;

static struct {
    rx_state_t state;
    uint16_t   pos;       /* bytes stored in btif_rx_buf (type byte at [0]) */
    uint16_t   header_len;
    uint16_t   payload_len;
} rx;

static void (*btif_packet_handler)(uint8_t packet_type, uint8_t *packet,
                                   uint16_t size);
static btstack_data_source_t btif_rx_ds;
static int btif_transport_opened;

static void btif_rx_reset(void) {
    rx.state = RX_W4_TYPE;
    rx.pos = 0u;
    rx.header_len = 0u;
    rx.payload_len = 0u;
}

static uint16_t btif_header_len(uint8_t type) {
    switch (type) {
        case HCI_COMMAND_DATA_PACKET: return HCI_CMD_HEADER_SIZE;
        case HCI_ACL_DATA_PACKET:     return HCI_ACL_HEADER_SIZE;
        case HCI_SCO_DATA_PACKET:     return HCI_SCO_HEADER_SIZE;
        case HCI_EVENT_PACKET:        return HCI_EVENT_HEADER_SIZE;
        case HCI_ISO_DATA_PACKET:     return HCI_ISO_HEADER_SIZE;
        default:                     return 0u;
    }
}

/* Payload length from a complete header (type byte at [0]). */
static uint16_t btif_payload_len(void) {
    switch (btif_rx_buf[0]) {
        case HCI_ACL_DATA_PACKET:
        case HCI_ISO_DATA_PACKET:
            return (uint16_t)((uint16_t)btif_rx_buf[3] |
                              ((uint16_t)btif_rx_buf[4] << 8));
        default:
            /* cmd [3], sco [3], event [2] -- last header byte is the
             * 8-bit parameter/total length. */
            return (uint16_t)btif_rx_buf[rx.header_len];
    }
}

static void btif_deliver_packet(void) {
    uint8_t type = btif_rx_buf[0];
    uint16_t size = (uint16_t)(rx.pos - 1u);
    /* Reset before handing over: the handler may close the transport. */
    btif_rx_reset();
    if (btif_packet_handler != NULL) {
        btif_packet_handler(type, &btif_rx_buf[1], size);
    }
}

static void btif_feed_byte(uint8_t b) {
    if (rx.pos >= (uint16_t)sizeof(btif_rx_buf)) {
        btif_rx_reset();
        return;
    }
    btif_rx_buf[rx.pos++] = b;

    if (rx.state == RX_W4_TYPE) {
        rx.header_len = btif_header_len(b);
        if (rx.header_len == 0u) {
            btif_rx_reset();   /* unknown type: resync on the next byte */
            return;
        }
        rx.state = RX_W4_HEADER;
        return;
    }
    if (rx.state == RX_W4_HEADER) {
        if (rx.pos < (uint16_t)(1u + rx.header_len)) return;
        rx.payload_len = btif_payload_len();
        if (rx.payload_len == 0u) {
            btif_deliver_packet();
        } else if ((uint32_t)rx.pos + rx.payload_len >
                   (uint32_t)sizeof(btif_rx_buf)) {
            btif_rx_reset();   /* overlong packet: drop, resync */
        } else {
            rx.state = RX_W4_PAYLOAD;
        }
        return;
    }
    /* RX_W4_PAYLOAD */
    if (rx.pos >= (uint16_t)(1u + rx.header_len + rx.payload_len)) {
        btif_deliver_packet();
    }
}

static void btif_rx_process(btstack_data_source_t *ds,
                            btstack_data_source_callback_type_t callback_type) {
    (void)ds;
    (void)callback_type;
    if (!btif_transport_opened) return;
    /* Bounded drain per run-loop pass so a busy controller cannot
     * starve the UI task. */
    uint32_t budget = 512u;
    uint8_t b;
    while (budget-- > 0u && btif_try_read(&b) == 0) {
        btif_feed_byte(b);
    }
}

static void btif_transport_init(const void *transport_config) {
    (void)transport_config;
    btif_rx_reset();
}

static int btif_open(void) {
    btif_init();
    btif_transport_opened = 1;
    btif_rx_reset();
    btstack_run_loop_set_data_source_handler(&btif_rx_ds, &btif_rx_process);
    btstack_run_loop_enable_data_source_callbacks(&btif_rx_ds,
                                                 DATA_SOURCE_CALLBACK_POLL);
    btstack_run_loop_add_data_source(&btif_rx_ds);
    return 0;
}

static int btif_close(void) {
    if (!btif_transport_opened) return 0;
    btstack_run_loop_remove_data_source(&btif_rx_ds);
    btif_transport_opened = 0;
    btif_rx_reset();
    return 0;
}

static void btif_register_packet_handler(
        void (*handler)(uint8_t packet_type, uint8_t *packet, uint16_t size)) {
    btif_packet_handler = handler;
}

static int btif_can_send_packet_now(uint8_t packet_type) {
    (void)packet_type;
    return btif_transport_opened && btif_tx_ready();
}

static int btif_send_packet(uint8_t packet_type, uint8_t *packet, int size) {
    if (!btif_transport_opened || size < 0 || (size > 0 && packet == NULL)) return -1;
    uint8_t type = packet_type;
    if (btif_send(&type, 1u) != 0) return -1;
    if (size > 0 && btif_send(packet, (uint32_t)size) != 0) return -1;
    return 0;
}

static const hci_transport_t hci_transport_btif = {
    .name = "BTIF",
    .init = &btif_transport_init,
    .open = &btif_open,
    .close = &btif_close,
    .register_packet_handler = &btif_register_packet_handler,
    .can_send_packet_now = &btif_can_send_packet_now,
    .send_packet = &btif_send_packet,
    .set_baudrate = NULL,
    .reset_link = NULL,
    .set_sco_config = NULL,
};

const hci_transport_t * hci_transport_btif_instance(void) {
    return &hci_transport_btif;
}
