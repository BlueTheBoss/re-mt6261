# Lava A3 (MT6261) — GSM Subsystem Research

**Date:** 2026-12-13 · **Scope:** the complete GSM path on this device —
silicon modem capability, stock MAUI GSM/L1/DSP architecture (from
`dump.bin`/`secmain.bin`/`alice2_decomp_translated.bin`), the ARM↔DSP
DPRAM interface, SIM/USIM, LAPDm, RR/MM/CC/SMS, AT surface, plus what the
public internet actually offers (OsmocomBB, Logicrom OpenCPU, SIM800/M66
AT manuals, ETSI specs) and what remains missing.

Confidence: **V** verified in disassembly/dump · **S** strong evidence ·
**H** hardware-probed · **U** unknown. Builds on `RESEARCH.md` §8 and
`docs/STOCK_RE.md` §12/§13.7 (both superseded where noted).

> ⚠️ RF safety/legal: transmitting on GSM requires a licence in most
> jurisdictions. Prefer a lab test BTS (low power, shielded where required)
> or receive-only probing. India still operates 2G (no shutdown date
> announced by Airtel/Vi/BSNL as of late-2026 reporting, ~200–250M feature
> phone users), so real-network registration is physically possible there —
> but a lab BTS is repeatable and lawful everywhere. Never overwrite RF
> calibration NVRAM (`CALIBRAT` region) — see `RESEARCH.md` §7.

---

## 1. Executive summary

- **Silicon vs build:** the MT6261D silicon is a full quad-band
  GSM/GPRS-Class-12 modem (HR/FR/EFR/AMR vocoders, A5/1–3 + GEA1–3
  ciphering, SAIC + VAMOS). The Lava A3 **board** uses 900/1800 MHz only,
  and the stock MAUI build **instantiates the voice/SMS GSM stack**
  (`L1, L1_2, RR, MM, CC, CISS, SMS, SIM, SIM_2, L4, RATCM` tasks created)
  but **not** the GPRS data plane (`TCPIP/SOC/WAP/PPP/LLC/SNDCP/SM/DATA`
  entries are NULL). In practice: 2G voice + SMS phone. (V)
- **Where the code lives:** no GSM bodies in primary MAUI except stubs.
  L3 handlers (CC/CISS/MM/RATCM/SMS/SIM-dispatcher/L4) are ALICE_2 main
  loops behind 12-byte descriptor stubs that hold pointers to 20-byte
  descriptor structs in sec-main RAM. RR, RSVA, L1/L1_2 loops and the
  whole SIM chain (17 bodies) are in sec-main. LAPDm is in sec-main,
  **unnamed** — found by wire-constant search, not strings. (V)
- **L1/DSP:** no DSP binary exists in any plaintext corpus. The DSP runs
  ROM-resident base code plus **dynamically loaded patches** (DPRAM
  `DDL_*` fields, §4) — the Island-A loader and the unexplained 34,611 B
  Island-B residual blob are the standing candidates for patch storage.
  The ARM side drives L1 through modem MMIO (TDMA @`0x83020000`,
  BSI/BPI @`0x83070004`) and DPRAM windows @`0x82200000`. (V/S)
- **Public prior art:** OsmocomBB gives the reference L2/L3 (layer23) and
  the L1CTL split architecture; Logicrom OpenCPU proves a full GSM stack
  on MT6261 modules (Quectel M66/M26/M56, SIM800) behind a small modem API
  (§5.2). **No public MT6261 L1 implementation exists** — fernly/wizio/DZ09
  are all no-GSM bare-metal. L1 must be transcribed from stock + the
  DPRAM map (§4), which DZ09's `dpram.h` now supplies in full.
- **Custom FW today:** `firmware/services/lapdm.c` (286 lines) implements
  the TX wire format only, simplified (no FRMR, single I-buffer, T200/N200
  simplified). No SIM driver, no L1 transport, no RR/MM/CC. GSM is the
  largest remaining gap (§7 plan).

---

## 2. Silicon modem capability (MT6261D Technical Brief v1.01, 2014)

| Capability | Spec |
|---|---|
| Radio | Integrated RF receiver (dual LNAs, quad-band quadrature mixer, integrated channel filter, 12 dB PGA in 6 dB steps) + transmitter (quad-band outputs, fractional-N synthesizer, integrated RFVCO/loop filter), DCXO 26 MHz with programmable cap array, 32K-removal low-power mode |
| Modem DSP | DSP subsystem with own memory, memory controller, interrupt controller; digital PM data path with baseband front-end; high-dynamic-range delta-sigma ADC (I/Q), 10-bit APC DAC, 6-pin BPI with programmable drive |
| Voice codecs | AMR (quad vocoders: AMR/EFR/FR/HR), echo suppression, noise reduction, sidetone generator, acoustic compensation filters; dial-tone generation, voice memo |
| Ciphering | A5/1, A5/2, A5/3 (circuit), GEA1/2/3 (GPRS); channel coding + equalization in modem |
| GPRS | Class 12, CS1–CS2/CS3/CS4 — **silicon/DSP capability** (DZ09 DPRAM map even has `DP_EGPRS_CHANNEL_CODEC_BASE`), not enabled in this Lava build |
| Interference | SAIC (single-antenna interference cancellation), VAMOS (R9, voice over adaptive multi-user channels on one slot) — DPRAM has dedicated SAIC/VAMOS control + BFI thresholds |
| Audio | Speech/audio ABB DAC shared path, I2S + DAI/PCM (GSM Rec. 11.10 DAI), stereo DACs for playback, 8 kHz PCM interface (DPRAM `DP2_SP_8KPCM_CTRL_BASE`) |
| SIM | Dual SIM/USIM controllers, HW T=0/T=1 protocol control (datasheet); SIM1 pins = GPIO37/38/39 mode 1 — exactly this board's pinmux |
| DMA | 16 dedicated DMA channels (AHB multi-layer bus) — the channel space `sddma` sweeps |

Board-level RF (filters, PA, antenna switch, band selection) is **not**
in the dump: the radio is specified 900/1800 only (official Lava page),
and the firmware's RF calibration lives in NVRAM LIDs (`NVD_CORE`
`MT00A000/MT00B000` 108 B records et al., structure only — values are
device-unique and redacted). Which external RF front-end parts sit on
ZB1803 is a schematics question (HalabTech ZB1803 package is gated, §5.4).

---

## 3. Stock GSM architecture (V)

### 3.1 Layer/task map

```
MMI (PlutoMMI-derived, sec-main/ALICE_2)
  └─ L4 / ATCI·GAS  (AT commands, URCs; dual-SIM arbitration dec 0xDD920)
       ├─ CC + CISS          (call control / supplementary services, CM)
       ├─ MM                 (mobility mgmt: attach, TMSI/IMSI, LU, auth)
       ├─ SMS (+SMSAL)       (04.11; store @SMSSimCust in FTL)
       └─ RR                 (radio resource: cell select, channel assign,
       │                      measurement reports, handover)
            └─ LAPDm         (04.06, SAPI 0/3 — sec-main unnamed builders)
                 └─ L1 / L1_2 tasks → L1SM (CIRQ-0 tail @0xF02F3CBA)
                      ├─ modem MMIO: TDMA 0x83020000, BSI/BPI 0x83070004
                      ├─ DPRAM windows @0x82200000 (§4) ⇄ DSP (ROM base +
                      │   dynamic-load patches)
                      └─ ABB/RF (0x82CD0000 AFE, RF calibration LIDs)
SIM/SIM_2 tasks ──► ALICE_2 dispatcher 0x1025A25C ──► 17 sec-main bodies
                    (GPIO37–39 / GPIO40–42, CTL1 clockgates, ATR, APDU)
```

Created task set (byte-verified, `RESEARCH.md` §3.1): `L1, L1_2, RR, MM,
CC, CISS, SMS, SIM, SIM_2, L4, RATCM` (+RSVA/USB/FT). Not created:
`LLC, SNDCP, SM, DATA, RATDM, EXT_MODEM, ABM, MBBMSDRV/2, MMS, NMS, SNS,
TCPIP, SOC, WAP, PPP…`. GPRS capability bits are still built (MS Radio
Access Capability bit-packer @ALICE_2 dec `0x1ABE4`: `MS GPRS/multislot/
ext dyn`), and an `MDGPRS` descriptor exists @primary `0x1001C320` — the
stack is compiled-in-but-dormant, not absent-by-silicon.

### 3.2 Message plumbing (how to read the bodies)

- **ILM layout:** `{+0 u16 src, +2 u16 dest-mod, +4 u16 ?, +6 u16 msg_id,
  +8 ptr local-para, +12 ptr peer-para}`.
- **KAL recv loop (shared):** recv → tag dest-mod → `dispatcher(ilm)` →
  free unless `ilm+0 == 0x67` (ownership sentinel).
- **Stubs are not bodies:** ALICE_2 12-byte stubs hold pool pointers to
  20-byte sec-main descriptor structs `{word0=main loop, word1=init fn,
  0, 0/word3, 0}` @`0xF036xxxx`. Always follow word0/word1.
- **Deep FSM dispatch:** byte-table switch helper in SRAM @`0x70008BAC`
  (never-returning BLX + inline tables).
- **Dispatch evidence (msg-id sets):** CC `{0x343,0x342,0x33F,0x344,0x32A,
  0x3CFA,0x1BEB}`, MM `0x2BF–0x2EE`, CISS `0x389–0x392`, RATCM
  `0x1D98–0x1DE0`, SMS `0x3EE–0x405`. RR: sec-main loop dispatches by
  `dest-mod − 43` → ctx-setter `0xF0304ED4` + FSM `0xF026B600` with four
  msg×state tables @`S+0x11FF58/120358/120758/120DB8` (S=`0xF02684CC`),
  state byte @`ctx+0x1D`. L1/L1_2 loops discriminate by msg thresholds
  `0x1363/0x3D11/0x1739`.
- **Timers** (`kal_create_timer @0x10033B68`): SIM 21/22, L4C 25/26,
  RAC 32/33, CC 15+inst, MM 13+inst, RRM 43+ret — timer IDs follow
  dest-mod allocation.
- **OsmocomBB mapping** (for transcription): RR→`gsm48_rr.c`,
  MM→`gsm48_mm.c` (T3210 family), CC→`gsm48_cc.c`+`transaction.c`,
  CISS→`gsm480_ss.c`, SMS→`gsm411_sms.c` (+SMSAL), SIM→driver+`comp128.h`
  (reference only — A3/A8 is on-card), L4→MNCC/ATCI, GAS→AT transport
  (no Osmocom equivalent; closest is L1CTL-style socket framing, and
  note MTK GAS ≠ Bluetooth SAP despite the name).

### 3.3 LAPDm (04.06) — located, wire format verified (V)

Unnamed in sec-main (zero `LAPD*` strings — hence earlier V-negatives;
wire-constant search found it, correction in `RESEARCH.md` §14.4):

| Piece | VA (sec-main) |
|---|---|
| Generic TX formatter | `0xF030C86C` (sec+0xA43A0) |
| UI-frame sender | `0xF02772D0` |
| SABM/DISC builder | `0xF02CA7D0` |
| 6-byte handler entries | `0xF02D3874/38B0/39BC/3AE4/3B34` |
| State actions | `0xF0276CD4–0xF0277218` |
| Dispatch table | `0xF0388150` (contiguous w/ RR FSM tables) |
| `L2_rand_fill_bit` flag | S+0x124, setter `0xF026EED8` (0x2B-pad vs random fill) |
| Send helper dest-mods | `0xF0302660`: `0x2B+sel`/`0x31+sel`, sel from `0xF0305158` ∈{0,1,4} → mods 43/44/47, 49/50/53 (RR group) |

Wire format: addr `(SAPI<<2)|(CR<<1)|1`; length octet `(len<<2)|1`;
I-frame `(Nr<<5)|(P<<4)|(Ns<<1)`; RR `…|1`; REJ `…|9`; SABM `0x3F`;
UA `0x63`; DISC `0x43`; DM `0x0F`; UI `0x03`. Totals: **21 B (SACCH) /
23 B (SDCCH/FACCH)**, padding `0x2B` or random per flag.

Custom `firmware/services/lapdm.c`: TX side implemented (emit +
establish + simplified T200/N200, RNR honoured on RX); **RX air-frame
parser + T200 delivery bodies still U** — the parser almost certainly
sits in the RR action bodies above; settle by byte-checking the
transcribed RR FSM against regenerated `secmain.bin`. No FRMR
generation; single-buffer I-frame (caller waits for ACK).

### 3.4 SIM/USIM chain (located V, transcription pending)

```
ALICE_2 dispatcher 0x1025A25C ──case veneers──► 17 sec-main bodies (S+0x10690…0x14528)
SIM clockgate:  0xF02F53E0  str 0x10/0x20 → [0xA0010324]  (CTL1 CLR bits 4/5)
Reset/ATR rx:   0xF028F2E4
ATR print + convention detect (direct/inverse): 0xF027FEC0
APDU builder:   0xF02FDB38  (CLA 0xA0 vs 0x80 by mode) + gate 0xF02FE8BA (err 0xA03)
DCL helper:     0xF02ADB40  (DCMG-C chunk64: 84 B structs, 0xA00F0000/0xA0100000, 47-entry SIM_DCL)
```

Pins (datasheet pinmux = board table): SIM1 GPIO37/38/39, SIM2
GPIO40–42, mode 1. VSIM LDOs identified; enabler caller still unlocated.
**COMP128/AES tables proven absent in every corpus** ⇒ A3/A8 runs on-card
(per 11.11) — do not chase crypto tables; chase ATR/EF/APDU bodies above.
ALICE_2 also exposes `+ESIMS` reporting and `dual_sim_uart_setting`.

### 3.5 L1/DSP boundary (V, with one correction)

- TDMA delay/counter: `0x1003A410` spins on `[0x83020000]`.
- BSI/BPI init loops; 8-byte entry arrays @`0x83070004`; `0x8301xxxx` +
  TOPSM timer init (identical words).
- DPRAM bank table: 14 pairs @primary `0x100BAF14` (sub-bank
  `0x82200000+0x800` first, then `0x82200000…0x82260000` step `0x10000`
  size `0x8000`, then `0x82100000…0x82150000`).
- **L1SM** `0xF02F3CBA` (CIRQ-0 ISR tail): reads status `u16[0x8302050C]`,
  latches to ctx+0x3C, bit-decodes → `0xF02B9F44`, acks `0x8000`/`0x7E0`,
  TOPSM timestamps. **Correction:** L1SM does *not* read DPRAM/mailboxes
  (earlier "speech handshake" note was scoped to the audio path).
- Speech handshake mailboxes @`0x82207C40/C5A/DC0/E60` belong to the
  audio sink (§4 map puts them in the speech/audio-control region —
  consistent).
- No DSP binary in plaintext: L1 execution evidence points to sec-main
  RAM code driving MMIO+DPRAM; the DSP itself is ROM-resident with
  dynamic-load patches (§4). Island-A expansion (`0x1005B8A0` loader,
  BE tables → DSP RAM banks `0x82040000/0x82130000/0x82260000`) is the
  known patch-loading mechanism on the ARM side.

### 3.6 AT / engineer surface (V)

132 AT candidates (119 ADR-confirmed): `AT+EKEY` test dispatcher (msgid
`0xC9`), `AT+CKPD`/`AT+CHLD`/`ATA`/`ATH`, SMS dispatch `AT+CMG…`/
`AT+CNMA` @ALICE_2 dec `0xA2442`, `+MMI_STR:` @`0x47ACC`. Engineer AT:
`+ECHIP:MT6261M` (note: reports the **M** suffix — a variant hint worth
checking against the package marking), `+EMFM:`, `+EKPT:`, `+EMOD:`,
`+MSDC:`, `+EMVI:`, `+EMAUDIO:`, SIM1/2 STATUS. Fast META decoded in EXT
(`0x10002CB4`, SRAM flag `0x12090` wait loop) + FactoryBin combine.
GAS = generic AT/UART byte transport for L4C/ATCI
(`MSG_ID_GAS_DATA_IND/REQ` dec `0x3928/0x3964`, owner arbitration
@dec `0xDD920`). USB stock = composite CDC-ACM+MSC; **no RNDIS/ECM**;
AT-over-CDC unproven (needs HW descriptor capture).

### 3.7 SMS/phonebook storage

`@SMSSimCust` (SMS store) in internal FTL/FAT12 (§7 of `RESEARCH.md`);
phonebook/SMS NV store `MP0C_003` (44,000 B) semantics still U. ALICE_2
MI surfaces: `mmi_phonebook_*`, UCM headset keys. Zero IMSI/TMSI/PLMN/
handover/TPDU vocabulary in ALICE_2 (V-negative) — all of that is
sec-main RR/MM.

---

## 4. DPRAM L1 interface — the ARM↔DSP contract (NEW: full map from DZ09)

DZ09's `dpram.h` (1,482 lines) is a complete MT6261 DPRAM register map —
the piece this repo was missing. Addressing: `DPRAM_BASE(v) =
0x82200000 + 2*v`; the offsets below are the byte offsets from
`0x82200000` as commented in the header (word index = offset/2).
Condensed to GSM-relevant windows:

| Offset | Window | GSM role |
|---|---|---|
| `0x7400` | DSP task status base | DSP/MCU status, MTCMOS, assert ctrl, DSP ROM version |
| `0x7414` | RX window | DSP→ARM RX window proc/freq fields |
| `0x7430` | TX window | ARM→DSP TX window |
| `0x743A` | Encryption | A5/GEA key/status (ARM programs, DSP enciphers) |
| `0x7444` | EQ channel codec | Equalizer + channel codec; FB/SB burst lengths (`0x7458/0x7464`) |
| `0x747E` | EQ SAIC | SAIC switch |
| `0x7498` | EQ control | Equalizer control |
| `0x74EA/7508/752A/755E` | VAMOS control/zeta/BEP/AMRQI | VAMOS + quality indication |
| `0x75CC` | Logical channel | TCH S0–S4 flags, SACCH S0 position |
| `0x75FC` | EGPRS channel codec | EGPRS (capability; dormant in this build) |
| `0x762A…0x76E4` | AMR ctrl/thresholds/trace, modem ctrl reserved | AMR BFI/SAIC thresholds, counters |
| `0x7704…0x786E` | NB_RESULT_RX0–7 | Neighbourhood measurement results (BSIC/RSSI feeding RR) |
| `0x787E` | SB result | Synchronisation burst results |
| `0x789E` | FB result | Frequency burst results |
| `0x78C0` | Fast USF report | GPRS fast uplink-status signalling (dormant) |
| `0x78FC` | **TX CCCH** | RACH bursts (12 words) |
| `0x7914` | **TX FACCH** | FACCH bursts |
| `0x792C` | TX RACH | Random-access burst |
| `0x7930` | TX RATSCCH | Rate-adaptation SACCH bursts |
| `0x7938` | **RX CCCH/PTCCH0** | Paging/access-grant decode fed to RR/L1 |
| `0x7952` | RX FACCH/PTCCH1 | |
| `0x796C` | RX SCH | Sync channel decode (frame number/BSIC) |
| `0x7974` | RX RATSCCH | |
| `0x797C…0x79BC` | TX TCH S0–S4 | Speech subflow 0–4 TX (SACCH interleaved) |
| `0x79CC…0x7A0C` | RX TCH S0–S4 | Speech subflow 0–4 RX |
| `0x7AD8` | Speech codec ctrl | Vocoder control |
| `0x7AEA` | Audio interface ctrl | 8 kHz PCM path to ABB (links `AUDIO_RESEARCH.md`) |
| `0x7B24` | 8K PCM ctrl | PCM framing |
| `0x7C6A` | AEC ctrl | Echo cancellation |
| `0x7C40` region | (local mailboxes `0x82207C40/C5A/DC0/E60`) | Speech sink status/poke — now locatable in this map |
| `0x7E86` | **Dynamic load field** | `DDL_TASK_FLAG`, `DDL_CHECK_POSITION`, `DDL_TASK_ID` — DSP patch loading handshake |

**Reading for implementation:** L1 bring-up = (1) DSP task-status
handshake at `0x7400`, (2) EQ/codec init, (3) FB/SB search results
(`0x787E/0x789E`) → SCH decode (`0x796C`) → frame sync, (4) BCCH/CCCH RX
window (`0x7938`) → RR cell selection, (5) RACH TX (`0x792C`) → LAPDm
SABM via TX windows, (6) TCH windows + speech ctrl for calls.
The `DDL_*` fields corroborate dynamic patch loading — the missing DSP
code is plausibly *patches on a ROM base*, loaded by the Island loader
(§3.5), with the 34,611 B residual blob as the prime suspect chunk.

---

## 5. Internet landscape

### 5.1 OsmocomBB — reference stack, not an MT6261 port (PARTIAL)

- OsmocomBB's MT6261 wiki page is minimal ("similar to MT6260 but less
  RAM; fernly must be changed slightly" + fernly6261 link). **No L1 for
  MT6261 exists there.** SIM800 page: many SIM800 modules include an
  MT6261 (SIM800H/L use MT62601); the suggested tooling is the vendor's.
- The transferable asset is **architecture**: layer23 (host L2/L3) talks
  to firmware L1 over **L1CTL** SAP messages; `virt_phy` swaps real L1
  for a virtual one speaking the same protocol. For this repo: implement
  L1 as a shim emitting L1CTL-shaped primitives into `lapdm.c`/RR —
  OsmocomBB layer23 code (`gsm48_rr/mm/cc`, `gsm411_sms`, libosmocore
  `lapdm`) is the transcription reference per body.
- ⚠️ The local clone `/tmp/opencode/osmocom-bb` referenced in
  `STOCK_RE.md` §12 is **gone** (ephemeral /tmp) — re-clone before
  transcription work.

### 5.2 Logicrom OpenCPU — proof a full MT6261 GSM stack ships (FOUND, binary-only core)

Waybyte's Logicrom runs on Quectel M66/M26/M56 and SIM800 (MT6261;
94 KB app RAM / 256 KB app ROM) with a proprietary core firmware behind
public headers (`waybyte/logicromsdk/include/modem.h`, inspected):
`md_sms_send/read/delete`, `md_call_dial/answer/hangup`, `md_cfun_set/get`,
`md_get_cellinfo` (MCC/MNC/LAC/CI/**ARFCN**/**BSIC**/RSSI/C1/C2 + 6
neighbours), `md_get_imei/imsi/ccid/operatorname/simprovider/
sim_phonenum`, `md_get_networktime`, `md_set_flightmode`,
`md_register_simdetect(gpio, level)`, `md_nvm_store/read` (**max 50 B ×
8 indices on MT2503/MT6261**). USB = CDC-ACM. This is the practical
external API surface of the same MAUI L4C stack stock Lava uses, and a
good checklist for what "GSM working" means. Core is binary + Windows
flasher (`Logicrom GSM Flasher v2.1.0`); headers/docs are public.

### 5.3 Module manuals — external behaviour reference (FOUND)

- **SIM800 Series AT Command Manual** (SimCom, public PDFs, V1.01–V1.12):
  complete MT6261-module AT surface (COPS/CREG/CGREG/CMGS/CCFC…).
- **Quectel M66 AT Commands Manual** (V2.x): GSM07.05/07.07/V.25ter +
  Quectel extensions (TCP/UDP/FTP/PPP, BT SPP/OPP/HFP AT).
- **SIM800L (MT6261) Hardware Design** (SimCom): speech modes HR/FR/EFR/
  AMR + echo cancellation/noise suppression — matches §2.
Use these to sanity-check Lava's ATCI/GAS surface (§3.6), not as L1 sources.

### 5.4 Other MT6261 MAUI dumps — cross-reference corpus (PARTIAL)

Repair-forum CM2 logs show many ZA1803-adjacent builds on the same
**MAUI.11C.W13.52** branch (e.g. `FISE61D_11C_PCB01_gprs_MT6261_S00.
MAUI_11C_W13_52_MP_V2_F45.bin`, `FLYCOM61D_11C…`) — same platform family
as Lava's `LAVA61M_2432_11C_HW`. Such dumps (where obtainable) are a
diffing corpus for GSM bodies: identical functions at shifted addresses
confirm transcription boundaries. ZB1803 schematics remain gated (§5 of
`DEEP_INTERNET_RESEARCH.md`).

### 5.5 Standards + test infrastructure (FOUND)

ETSI spec PDFs are freely available: **04.06 LAPDm**, **04.08 L3
(RR/MM/CC)**, **04.11 SMS**, 05.01/05.02/05.03 (physical/channel coding),
05.08 (RR radio), **11.11 SIM–ME**, 11.14 SAT. Test BTS options:
**OsmoBTS/osmo-nitb** (OsmocomBTS + OsmoNITB), **YateBTS**, **OpenBTS**
(all + SDR front-end, e.g. LimeSDR/USRP-class), **gr-gsm** for RX-only
scan/capture. For the proof ladder (§7) a local OsmoNITB/YateBTS cell is
the repeatable choice; India 2G being live (§1 box) additionally allows
real-network registration tests in-country.

### 5.6 What does not exist publicly (confirmed by search)

No MT6261 L1 source/binary, no FSPI-style L1 register manual beyond
DZ09's `dpram.h`, no BTIF-style GSM driver in wizio/DZ09/fernly (all
explicitly "no GSM"), no open MT6261 DSP microcode. PlutoMMI (leaked
MAUI source) covers the MMI layer only — useful for UCM/phonebook
semantics, not RR/MM.

---

## 6. Gap register (updated)

| # | Gap | Status after this research |
|---|---|---|
| G1 | L1 DSP microcode location/format | Still U — ROM base + dynamic-load patches (§4 `DDL_*`); Island-A loader + 34,611 B residual are the suspects. New: DZ09 map gives the patch handshake fields to probe |
| G2 | RX air-frame parser + T200 delivery bodies | Still U — narrowed to RR action bodies around `0xF0388150`; byte-check against `secmain.bin` |
| G3 | SIM ATR/EF/APDU transcription | Located (VAs §3.4), not transcribed. 11.11 + Logicrom SIM semantics available |
| G4 | RR FSM tables (4 msg×state tables) | Located (S+0x11FF58…), not transcribed |
| G5 | MM/CC/CISS/SMS bodies | Located (ALICE_2 loops + dispatch sets §3.2), not transcribed; OsmocomBB layer23 is the mapping reference — **re-clone required** |
| G6 | RF calibration LID semantics | U (structure only, values redacted). Schematics gated |
| G7 | EGPRS enablement | DSP capability present (§4 `0x75FC`), tasks not created — build-config question, not silicon |
| G8 | Which RF front-end parts on ZB1803 | U — schematics gated |
| G9 | AT-over-USB-CDC on stock | U — needs HW descriptor capture |
| G10 | `+ECHIP:MT6261M` variant implication | S — check package marking vs engineer AT |

---

## 7. Implementation plan (custom FW) — proof ladder

Ordered so each stage is independently testable; follows T-01…T-54
(`RESEARCH.md` §8) updated with §4/§5 assets:

0. **Infra** — KAL recv-loop semantics, ILM alloc/free (0x67 sentinel),
   timer wheel from `kal_create_timer` IDs, descriptor resolution
   (word0/word1). *Test: host simulator unit tests.*
1. **SIM driver** — clockgate (`0xA0010324` bits 4/5), reset/ATR
   (`0xF028F2E4`), convention detect (`0xF027FEC0`), APDU (`0xF02FDB38`) —
   transcribe against 11.11. *Test: ATR bytes from a real SIM on HW;
   Logicrom `md_register_simdetect` semantics for detect GPIO.*
2. **DPRAM L1 shim** — DSP status handshake (`0x7400`), EQ init,
   FB/SB→SCH sync results, CCCH RX window pumping, RACH/FACCH/CCCH TX
   windows (§4). *Test: register on lab BTS (OsmoNITB/YateBTS) or
   observe BCCH decode; WDT budget for cell search.*
3. **LAPDm RX** — parser + T200 reusing stock builder bodies as oracle;
   plug into existing `lapdm.c` TX. *Test: SABM→UA establishment on lab BTS.*
4. **RR** — cell select/reselect (measurement reports from
   `NB_RESULT_RX*`), channel assignment, SACCH. Transcribe 4 FSM tables.
   *Test: MM attach (IMSI/TMSI) on lab BTS.*
5. **MM/CC/CISS/SMS** — OsmocomBB layer23 mapping per body; SMS via
   SAPI3 + `@SMSSimCust` semantics. *Test: MO/MT call + SMS on lab BTS;
   speech via TCH windows + 8K PCM → AFE route (`AUDIO_RESEARCH.md` Phase 0/1).*
6. **Dual-SIM** — L1_2/SIM_2 bring-up mirroring SIM1 (GPIO40–42).

Risks: RF-calibration corruption (never write `CALIBRAT`), WDT expiry
during long searches (feed from L1 search loop), PLL/TDMA timing (use
stock `0x1003A410` idiom), and the G1 patch-format unknown gating real
DSP L1 — if patches prove mandatory, Phase 2 becomes "replay stock
dynamic-load sequence from dump" rather than clean-room DSP programming.

---

## 8. Sources

**Local (primary):** `docs/STOCK_RE.md` §12/§13.7 (GSM waves, msg-id
sets, SIM chain, LAPDm resolution); `RESEARCH.md` §3.1/§8 (task table,
backlog); `firmware/services/lapdm.c` (TX implementation);
`AUDIO_RESEARCH.md` (speech/AFE path); DZ09 `dpram.h` clone at
`/tmp/opencode/deep_research/DZ09/Source/Lib/MT6261/Drivers/dpram.h`.

**Internet (fetched 2026-12-13):**
- MT6261D Technical Brief v1.01 (2014-10-21) — modem/RF/BT/FM features, pinmux, mode selection (§2)
- OsmocomBB MT6261 + SIM800 wiki; OsmocomBB Virtual_Um/L1CTL architecture — <https://osmocom.org/projects/baseband/wiki/MT6261>
- Logicrom: `waybyte/logicromsdk` `include/modem.h` + platform table (M66/M26/M56, SIM800 on MT6261) — <https://github.com/waybyte/logicromsdk>, <https://docs.logicrom.com>
- SimCom SIM800 Series AT Command Manual V1.10 + SIM800L(MT6261) Hardware Design — <https://simcom.ee/documents/SIM800L/>
- Quectel M66 AT Commands Manual V2.1 — <https://www.quectel.com/content/uploads/2021/03/Quectel_M66_Series_AT_Commands_Manual_V2.1.pdf>
- ETSI: GSM 04.06 / 04.08 / 04.11 / 05.03 / 11.11 PDFs — <https://www.etsi.org/deliver/etsi_gts/04/0406/03.09.00_60/gsmts_0406sv030900p.pdf> et al.; 3GPP GSM spec index — <https://www.3gpp.org/specifications-technologies/specifications-by-series/gsm-specifications>
- YateBTS / OpenBTS / gr-gsm test-BTS references — <https://yatebts.com/documentation/concepts/gsm-concepts/>
- India 2G status reporting (ET/Datasim/M2M.Global, Oct–2026) — no shutdown date announced
- CM2 firmware logs for MAUI.11C.W13.52 MT6261 builds (FISE61D et al.) — gsmhosting Infinity-Box threads
