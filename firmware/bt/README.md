# Bluetooth host stack port (BTstack → MT6261)

Status: **port started, not yet linked into firmware.**

This directory holds the MT6261-specific glue for [BTstack]
(BlueKitchen GmbH), used as the host stack instead of writing HCI,
L2CAP, RFCOMM, SDP and the profiles from scratch.

- Reference checkout: `refs/btstack/` (gitignored; `git clone
  https://github.com/bluekitchen/btstack.git`). BTstack is **not yet
  vendored** into `firmware/`; the port files are compiled against the
  reference checkout's headers until the subset is copied in with its
  license notices.
- **License:** BTstack's BSD-style license has a non-commercial clause.
  Personal/hobby use is covered; a commercial product needs a license
  from BlueKitchen. Do not copy BTstack code into a commercial build
  without checking this.

## What exists

| File | Role |
|---|---|
| `btstack_config.h` | Classic-only config, no heap, small buffers, one connection |
| `hci_transport_btif.c/.h` | `hci_transport_t` over the polled BTIF FIFO (`hal/btif.c`): H4-shaped RX state machine on a run-loop data source, byte-wise TX |
| `hal_cpu.c/.h` | Critical-section shims for the embedded run loop (single saved-CPSR slot) |
| `hal_time_ms.h` | `hal_time_ms()` from GPT4 |

The transport is host-compiled clean against `refs/btstack/src`
(`gcc -std=c99 -Wall -Wextra -c ... -Ifirmware -Ifirmware/bt
-Irefs/btstack/src`).

## Hardware blocker (must be solved first)

The BT core does not answer HCI yet: `btpatch` reports
`acks=0 rxtot=0 sta=0060` even with the BTIF clock gates set and with
GDMA ring descriptors configured. No host stack can proceed past
`HCI_Reset` until the core's power/reset/TOPSM sequence is cracked
(ROADMAP Phase 3.3; see `docs/reports/` BT sections). BTstack will be the
harness for that bring-up once linked: its HCI init sequence gives a
clearer failure signal than the raw FIFO probes.

## Next steps

1. Vendor the needed BTstack source subset with its license, choose
   profile set (GAP/SSP, SDP, RFCOMM, SPP, HFP, A2DP source, AVRCP).
2. Link a separate `fw_bt_gfh.bin` target (keep the main image stable
   while the stack is incomplete).
3. Place all BTstack static buffers in `.psram_bss` and give the stack
   its own task stack in PSRAM (the UI task has no headroom).
4. Bring up the controller (`HCI_Reset` → Read Local Version → Read
   Buffer Size), then the profiles.
