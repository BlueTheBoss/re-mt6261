/*
 * BTstack configuration for the Lava A3 / MT6261 port.
 *
 * Classic-only (the MT6261 BT core is BT 3.0 + EDR; there is no LE
 * controller), no heap, no stdio. Buffer sizes are deliberately small:
 * every BTstack buffer is static and must be placed in PSRAM on this
 * part (12 KB of SYSRAM total). The controller's real ACL MTU is not
 * known yet -- it will be read from the Read Buffer Size HCI command
 * during bring-up and this payload size adjusted to it.
 */
#ifndef BTSTACK_CONFIG_H
#define BTSTACK_CONFIG_H

/* Port features */
#define HAVE_ASSERT
#define HAVE_EMBEDDED_TIME_MS

/* BTstack features */
#define ENABLE_CLASSIC
#define ENABLE_LOG_ERROR

/* Buffer configuration */
#define HCI_ACL_PAYLOAD_SIZE 1024
#define HCI_INCOMING_PRE_BUFFER_SIZE 0

/* Instance limits: one phone link at a time, one profile per type. */
#define MAX_NR_HCI_CONNECTIONS 1
#define MAX_NR_L2CAP_CHANNELS 4
#define MAX_NR_L2CAP_SERVICES 3
#define MAX_NR_RFCOMM_CHANNELS 1
#define MAX_NR_RFCOMM_MULTIPLEXERS 1
#define MAX_NR_RFCOMM_SERVICES 2
#define MAX_NR_SERVICE_RECORD_ITEMS 8
#define MAX_NR_AVDTP_CONNECTIONS 1
#define MAX_NR_AVDTP_STREAM_ENDPOINTS 2
#define MAX_NR_AVRCP_CONNECTIONS 1
#define MAX_NR_HFP_CONNECTIONS 1

/* Bonding store (backed by the NOR/SD key DB once the link works). */
#define NVM_NUM_LINK_KEYS 8
#define NVM_NUM_DEVICE_DB_ENTRIES 8

#endif /* BTSTACK_CONFIG_H */
