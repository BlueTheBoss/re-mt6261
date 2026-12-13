# Lava A3 (MediaTek MT6261) — Comprehensive Research Report

**Date:** 2026-12-13 · **Scope:** retail identity and variants, MT6261 silicon,
Lava A3 board hardware (byte- and hardware-verified from this repo's dumps),
stock MAUI firmware anatomy, subsystems (GSM/BT/audio/SD/camera/FM/display),
flashing/BROM, the open-source ecosystem, and this repo's bare-metal recreation.

**Confidence legend:** **V** = verified in disassembly/dump · **S** = strong
string/literal evidence · **H** = hardware-probed on the unit in this repo ·
**U** = unknown/open. Web-marketing claims are flagged as such and cross-checked
against V/H evidence in §9 (discrepancy table) — aggregator specs for this
phone are frequently wrong.

> ⚠️ Keep `dump.bin` private: it contains device-unique NVRAM (IMEI, RF
> calibration, BD_ADDR). Never overwrite bootloaders `0x000000–0x00A000` or
> FTL/NVRAM `0x2B5000–0x300000`; the only safe custom slot is `0x00A000–0x2B5000`.

---

## 1. Executive summary

- The **Lava A3** is an Indian-market, dual-SIM (GSM+GSM, 900/1800 MHz)
  candybar feature phone launched **April 2019** at roughly **₹949–1,295**,
  built on MediaTek's low-end **MT6261** feature-phone SoC. It was repeatedly
  re-marketed as **A3 Torch / A3 Vibe / A3 King / A3 Power** through ~2026 on
  the same platform (evidence in §2.2).
- The unit in this repo is a **2019 original**: board
  `ZB1803_INDIA_PCB01_GSM_MT6261_S00`, stock build
  `ZB1803_INDIA_PCB01_GSM_MT6261_S00.LAVA_A3_032_024_V3.0_M017_20191107_ENG_IN.BIN`,
  HW tag `LAVA61M_2432_11C_HW` (2019/11/07). (V)
- Silicon: **ARM7EJ-S @ ~260 MHz**, 26 MHz XTAL, no MMU, Thumb + ARM,
  integrated analog baseband/PMU/RTC, integrated Bluetooth 3.0 BR/EDR,
  internal FM radio (FSPI), 4 MB PSRAM window, external 4 MB SPI-NOR on
  this board. (V/H)
- Software: **MediaTek MAUI on Nucleus PLUS 1.11.19 (KAL)** — a task/ILM
  message-passing RTOS, not a superloop. 108 task slots, **41 created**;
  crucially the GPRS data plane (`TCPIP/SOC/WAP/PPP…`) is configured but
  **not instantiated** in this build, so in practice it is a 2G voice/SMS
  phone despite the SoC's GPRS-Class-12 capability. (V)
- This repo contains a complete reverse-engineering campaign (all embedded
  images decompressed byte-exact) plus an independent bare-metal/FreeRTOS
  recreation (`BareOS`) that is HW-verified for boot, display, keypad, USB
  console, SD PIO/FAT32 (root-only), internal FTL read-only, torch, battery
  gauge and headset detect — but **not yet** for GSM calls/SMS, camera,
  FM tuning, BT profiles, or real PCM audio. (§8)

---

## 2. Retail identity

### 2.1 Original Lava A3 (2019)

| Item | Value | Source quality |
|---|---|---|
| Launch | April 2019 (official listings: 28–29 Apr 2019) | Aggregators (GadgetsNow, Comparos) |
| Price (India) | ₹949–1,265 depending on date/site (₹1,073–1,195 also listed) | Aggregators — treat as a band, not a point |
| Form | Bar/candybar, keypad | Official + photos |
| SIM | Dual SIM, GSM+GSM, 900/1800 MHz both slots | Official |
| Display | 1.77″ TFT, 128×160 px (QQVGA), ~116 ppi | Aggregators |
| Camera | 0.3 MP rear (640×480), no flash, digital zoom | Aggregators |
| Battery | 1750 mAh Li-ion, user-replaceable | Consistent across all sources + this unit (charger/AUXADC verified H) |
| Storage | microSD up to 32 GB | Official Lava page |
| Audio jack | 3.5 mm | All sources |
| Colours | Grey, Dark Blue (2019); Dark Blue, White Beige (Torch) | Aggregators / official |
| Extras marketed | FM with recording, auto call recording, torch, MP3/3GP/MP4, polyphonic ringtones, alarm/calculator/stopwatch/calendar, limited phonebook | Aggregators |

### 2.2 The A3 family — Torch / Vibe / King / Power (U, strongly S)

Search evidence shows the same product line re-sold for years:

- **A3 Torch** — current official Lava page (`lavamobiles.com/featurephones/a3-torch`):
  1.8″ (4.6 cm) QQVGA 128×160, 65/262k colours, dimensions
  **118.22 × 49.94 × 14.75 mm**, 1750 mAh, microSD ≤32 GB, phonebook 1000,
  SAR <1.6 W/kg, dual-colour/“4-LED” torch marketing, 6-days battery claim,
  wireless FM + recording, auto call recording, Number Talker, 22 languages
  read / 7 read+write (English, Hindi, Tamil, Kannada, Telugu, Gujarati,
  Punjabi), colours Dark Blue / White Beige. Officially lists **GPRS: No,
  EDGE: No, Java: No** — see §9.
- **A3 Vibe** — listed ~2023, ₹1,150–1,290, explicitly “CPU Type MT6261”
  in firmware-flash listings, same 1750 mAh / 1.77″ / 0.3 MP template.
- **A3 King / A3 Power** — same template in retailer/unboxing listings.
- Firmware filenames confirm the shared platform: e.g.
  `ZB1803_INDIA_PCB01_gsm_MT6261_S00.LAVA_A3_TORCH_M_032_024_V4_M002_20250922_BGD.bin`
  (a 2025 Bangladesh Torch build, ZB1803 PCB01 MT6261 — same board family
  as this repo's 2019 unit).

**Conclusion (S):** A3/Torch/Vibe/King are marketing variants of one ZB1803
MT6261 platform. Exact per-variant hardware deltas (torch LED count,
vibration motor populated or not — this 2019 unit has **none**, §5.6 —
flash size 3 MB vs 4 MB in some Torch dumps, §5.1) are **not documented**
and must be checked per-unit before cross-flashing firmware.

### 2.3 Market context

Lava International (Indian handset maker) sold the A3 in the ultra-low-cost
 segment for users needing long battery life, dual-SIM voice/SMS, FM radio
and a torch — typically as a secondary/"feature" phone. At ~₹1,000 it
competed with other MT6261/SC6531-class keypad phones (itel, Cellecor,
Intex, etc. — dozens of brands shipped the same SoC, §3.3). The 2G-only
radio is now a practical limitation in markets shutting down 2G, though
900/1800 GSM voice rural coverage persisted in India through the period
covered by these listings.

---

## 3. The MT6261 SoC family

### 3.1 What it is

Introduced **2014**, the MT6261 is MediaTek's low-end feature-phone SoC —
a reduced version of the MT6260. It is a monolithic GSM/GPRS baseband SoC
integrating application CPU, modem/DSP, analog baseband, PMU and RTC.
Most phones shipped with 3–4 MB flash and little/no Java ME or MRE app
support (MRE-enabled variants expose only ~64 KB–900 KB RAM to apps).
([Legacy Portable Computing Wiki — MTK systems-on-chip/MT6261](https://lpcwiki.miraheze.org/wiki/MTK_systems-on-chip/MT6261))

### 3.2 Variants

| Variant | Internal/external flash | Notes |
|---|---|---|
| MT6261 | (family default) | Generic name in BROM `HW=6261:8000` |
| MT6261A | External 8/16 MB | |
| MT6261D | Internal 4 MB (32 Mbit) | Datasheet: quad-band GSM/GPRS SoC |
| MT6261M | Internal 3 MB (24 Mbit) | Explains 3,145,728-byte reads in some Torch firmware dumps |

This repo's unit reports `HW=6261:8000, SW=CB01:0001, BROM 0x05` (V) and
carries an **external Winbond `0xEF7016` 4 MB SPI-NOR** (V/H) — i.e. board
flash, whatever the package suffix. **Do not assume the suffix from the
marketing name “MT6261”.**

### 3.3 Core specifications

| Block | Spec | Evidence |
|---|---|---|
| CPU | ARM7EJ-S, up to **260 MHz** (MPLL from 26 MHz XTAL, multipliers o0–o4), ARMv5TE, Thumb, no MMU | Wiki + this repo (V/H: o0–o4 live switching verified) |
| Modem | GSM quad-band silicon (850/900/1800/1900), GPRS Class 12, EDGE-capable per datasheet marketing; AMR voice codec | Datasheet briefs; **board/build use 900/1800 voice only (§7.1)** |
| RAM | 4 MB PSRAM in-package/window @ `0x00000000` when `EMI_REMAP=3` (stock mode) | Wiki + V/H |
| On-chip SRAM | ~52 KB usable on this board (`0x70000000–0x7000B000` ceiling; BROM boundary table) | V |
| Bluetooth | Integrated BT **3.0** BR/EDR controller (no BLE) on BTIF | Wiki + V (§7.2). Retail “v2.0” is stale (§9) |
| Camera | VGA-class support, HW JPEG encode/decode assist | Wiki/datasheet |
| Video | MPEG-4/H.263/H.264 decode acceleration claimed | Wiki/datasheet |
| Audio | Analog baseband (ABB) DAC/ADC + DSP DPRAM path; 64-poly wavetable MIDI synth (WT20K soundbank class on MAUI) | V + MAUI wiki |
| FM | Internal FM radio on FSPI (`0xA0260000`) — no external FM chip on this board | V (§5.5) |
| Peripherals | GPIO, WDT, GPT timers, DMA/GDMA, 3×UART, keypad scanner, PWM, 2×SIM, I²C×2, MSDC×2 (SD), SFI serial flash, LCD serial interface, camera interface, 2D GFX, USB (MUSB), SEJ/CHE security engine, AUXADC | Fernly memory map (MT6260-family, shared map) + V on this board |
| Security | Signed bootloaders (SHA-1 trailers, GFH `sig=1`); main MAUI slot accepts `sig=0` — the custom-firmware opening (§6.1) | V |

Contemporaries: Spreadtrum **SC6531** (same market tier), MediaTek MT6260
(up-market sibling), and Nokia/HMD **Series 30+** phones (e.g. Nokia 130
2017) — Series 30+ is a heavily customised **MAUI** on the same class of
MediaTek hardware.

### 3.4 Toolchain note

ARM7EJ-S means `arm-none-eabi-gcc -march=armv5te`; no Thumb-2, no MMU,
no NEON. This repo and prior art (Fernly, wizio-mtk) all target exactly that.

---

## 4. Lava A3 board — identity of the unit in this repo (V/H)

| Property | Value |
|---|---|
| Board | `ZB1803_INDIA_PCB01_GSM_MT6261_S00` |
| HW tag | `LAVA61M_2432_11C_HW`, 2019/11/07 |
| Stock build | `…LAVA_A3_032_024_V3.0_M017_20191107_ENG_IN.BIN` (ENG_IN = English/India) |
| `dump.bin` | 4,194,304 B (4 MB), SHA-256 `104b5670…589c7e` — **re-verified 2026-12-13** |
| `brom.bin` | 65,536 B, SHA-256 `7409a962…8d61` — **re-verified 2026-12-13** |
| SoC IDs | `HW=6261:8000`, `SW=CB01:0001`, BROM `0x05` |
| USB BROM ID | `0E8D:0003` (hold `0` or `*` while plugging in powered-off phone) |

Full detail: `README.md`, `RESEARCH.md`, `docs/HARDWARE_NOTES.md`,
`docs/FLASH_MAP.md`, `docs/STOCK_RE.md` (§§1–6).

---

## 5. Board hardware (verified)

### 5.1 Memory and flash

- **SPI-NOR:** Winbond `0xEF7016`, 4 MB / 32 Mbit, XIP at `0x10000000`;
  last 1 MB (`0x300000–0x400000`) is erased `0xFF` on this unit. (V)
  Some Torch firmware dumps read only 3 MB — variant difference (§2.2, §9).
- **PSRAM:** 4 MB window at `0x00000000`, only when `EMI_REMAP=3` (stock
  runs mode 3; BROM leaves mode 0). (V)
- **SYSRAM:** `0x70000000–0x7000B000` (52 KB ceiling everything relies on;
  BROM boundary words @`0xFFF00020`). (V)
- **Peripherals:** `0xA0000000–0xA0FFFFFF`; modem/DSP `0x82000000–0x82CFFFFF`
  (DPRAM `0x82200000`, AFE `0x82CD0000`); modem peripherals `0x83000000+`;
  BootROM `0xFFF00000` mirrored every 64 KB. (V)

Flash map (essentials; full table in `docs/FLASH_MAP.md`):

| Flash offset | Contents |
|---|---|
| `0x000000–0x000800` | `SF_BOOT` header |
| `0x000800–0x002800` | BL1 (signed GFH, loads SRAM `0x70006000`) |
| `0x002800–0x00A000` | EXT_BOOTLOADER (signed GFH, XIP) |
| `0x00A000–0x00A5B0` | Main MAUI GFH header (**`sig=0`, unsigned**) |
| `0x00A5B0–0x0C2FDC` | Primary MAUI ROM (756,268 B) |
| `0x0C33DC–0x2B478C` | Secondary ALICE image (nested GFH) |
| `0x2B4800–0x2B5000` | `LAVAMOD2` vendor data |
| `0x2B5000–0x300000` | FTL/FAT12/NVRAM — **never overwrite** |
| `0x300000–0x400000` | Erased tail |

### 5.2 Display

- Panel is **either ST7735S (`0x89F0`) or GC9106 (`0x9108`)**, 128×160 RGB565
  — both drivers compiled into stock, selected by **GPIO47 pull-down strap**.
  (V; which panel a given unit has is a 30-second HW probe, §10.)
- Serial LCD interface (SIF) @ `0xA0450F80/0F90`; stock init streams at
  primary `0x1002D38C` (ST7735S-A, 1,240 B) / `0x1002D010` (GC9106, 882 B),
  plus a SANGLONG variant. Backlight = PMU ISINK0/1/2 (`0xC00/C10/C20`);
  LCD uses ISINK0, clamped 0–7 (no dimming scale beyond that). (V)
- Custom-FW fixes already applied: `GPIO_DIN` offset `0x0400`, no blocking
  `LCD_STA&1` stall, SIF clock from 26 MHz XTAL when MPLL off, GPIO45
  mode-1 reset. (H)

### 5.3 Pinmux / GPIO (stock board table @ `0x10083C14`, V)

Fully decoded: keypad KCOL/KROW pins; **SD pins GPIO31–36 mode-1**;
GPIO47 panel strap; camera SCCB pairs; **SIM1 GPIO37–39, SIM2 GPIO40–42**
(dual SIM); torch LED on **GPIO1** (H, `firmware/hal/torch.c`);
headset detect **GPIO52** = `DIN1` bit 20 / EINT23 (H — supersedes the
earlier AUXADC ACCDET hunt); SPI pins 26–29 are actually camera mode-1 —
the SPI controller @`0xA01E0000` is **proven unused** on this board. (V)

### 5.4 Power and clocks

- RTC `BBPU/WRTGR` battery latch with the full stock tail (ungate 26 MHz,
  `BBPU|=0x430C` + commit, clear `RTC_PDN1[3:1]`, `POWERKEY1/2=0xA357/0x67D2`,
  `OSC32CON`, `STRUP_CON0/CON2`, `PMIC_CTRL9` WDT timeout `0x37`). Missing
  any of it = phone dies when PWRKEY is released. (V/H — cold battery boot
  verified in custom FW.)
- MPLL o0–o4 (~260 MHz max), live switching HW-verified. WDT code255 ≈
  2.4–3 s (~10 ms/step, measured H).

### 5.5 Audio, FM, camera, BT, SD (summary — details in `AUDIO_RESEARCH.md`, `SD_RESEARCH.md`, `RESEARCH.md` §6)

- **Audio path (stock):** ARM never programs a DAC. Chain is
  player → `pcmRouteService` → `PcmSink` byte-copy (no byte-swap) of PCM
  frames into **DSP DPRAM `0x82200000`** (dest = base + bank<<16 + off<<1)
  → DSP firmware → ABB DAC → PMU speaker amp (`0xA0700D00`, field-setter
  `0x10036C14`, SPK enable `0x10011898`). AFE clocks via table at
  `0xF036BAC0` (`0x10033D88`); AFE regs `0x82CD0000` (HW winner) vs
  `0x82CE0000` 1-bit gate — both real, different roles. Custom FW today
  only beeps by toggling the amp; real PCM needs the §8 spec in
  `AUDIO_RESEARCH.md` (Phase 0 HW experiment still pending). (V, audio U)
- **FM:** internal FSPI @`0xA0260000`, 31-entry init table extracted
  (`0x1008467A`), transport mirrored — but HW reads return 0; the missing
  piece is the ALICE_2 PMU power sequence (`0xA0700A00/04/10/24/30`
  domain). Headset wire = antenna. (V, FM U — `fmprobe` next.)
- **Camera:** stock drivers/init tables for **GC6133 / GC6153** in ALICE_2;
  HW-SCCB not yet replicated, data pins idle low with no latchable pullup.
  Presence probable, sensor ID **unconfirmed** (pending `cam10` waveform
  probe). Retail “0.3 MP VGA” is consistent with these sensors. (S/U)
- **Bluetooth:** integrated BT 3.0 core, BTIF @`0xA00B0000`. Patch payload
  29,224 B (122 chunks) @ XIP `0x1007C9E6`; HCI script params = stock
  LID79 (`MP33_004`, 47 B) defaults extracted from sec-main `0xF03697D0`.
  Audit headline: in stock, `bt_patch_download()`/`bt_hci_script_run()`
  had **zero callers** (dead code) — “TX proven” was FIFO acceptance only.
  This repo now wires `btpatch [pump|down|seq]` + `btnvr`; HW verdict
  (does RX emit events after patch?) still pending. Host stack
  (L2CAP/RFCOMM/A2DP/HFP/pairing) entirely unimplemented in custom FW. (V/U)
- **SD/MSDC0** @`0xA0130000`: stock uses DMA (`DMAEN` bit17, GDMA ctx
  `0xF0057CA4`); custom FW production path is **PIO, HW-verified** (CMD0/8/
  ACMD41/2/3/7, CMD16 SDSC-only, divider auto-trial 32→2 by `0xAA55`
  signature, GPT4-timeboxed waits). DMA experiment (`sddma`) implemented
  but parked pending a `match=1` HW verdict. Root-dir-only, first-512 B
  reads — no FAT chain walking yet (§7.3). (V/H)

### 5.6 Sensors verdict (H)

- **Exist:** AUXADC analog inputs — VBAT, charger/ISENSE, headset AUX.
- **Do not exist on this unit:** accelerometer, touch, GPS, and —
  despite “Vibration: Yes” marketing — **no vibrator motor is populated**
  (VIBR LDO enables electrically; ×2 HW tests, zero sensation, zero
  `vibrat*` strings in any corpus). Closed — do not re-probe.

---

## 6. Stock software architecture

### 6.1 Boot chain and the unsigned slot (V)

BROM (`0xFFF00000`, reset→`0x3C`, SRAM boundary @+0x20) → BL1 (`sig=1`,
→SRAM `0x70006000`) → EXT_BOOTLOADER (`sig=1`, XIP) → primary MAUI
(**`sig=0`**). Function-level inventory: 1,238 functions
(BROM 686 / EXT 424 / BL1 128). SHA-1 trailers (`MTK_FEND`) recompute-match
on the signed images; the MTK signing key is **not** in the dump and cannot
be recovered (accepted limitation).

**The custom-firmware opening:** EXT GFH validation
(`02E28→030D8→03412→0339C/03990`) checks magic/tag/bounds and requires
exactly `sig=0, sig_len=0` on the unsigned path — **there is no hash
verification in EXT**. EXT then jumps to `hdr + jump_off` = `0x1000A5B0`.
`firmware/boot/mk_gfh.py` writes exactly that header. USBDL entry:
hold `0`/`*` powered-off → `0E8D:0003` → 4-byte sync `A0 0A 50 05` →
dispatcher `0x061F6`; `simple_da` is host-commanded (`CMD_JUMP_DA=0xD5`).

### 6.2 MAUI / Nucleus PLUS / KAL (V)

MAUI = MediaTek Advanced User Interface, proprietary platform based on
**Nucleus PLUS RTOS** (this build: 1.11.19). (Wiki + V)
Architecture: KAL-style tasks with per-module queues (`<NAME> Q`),
interleaved messages (**ILM**: `{u16 src, u16 dest-mod, u16 ?, u16 msg_id,
ptr local-para, ptr peer-para}`), HISRs (`VISUHISR, DRVHISR, GFXHISR,
L1_HISR, TIMER_HISR…`), event scheduler, named mutexes, pools
(`SYSPOOL/INTSRAM/INTVECT`). Stage-2 init → scheduler dispatch
`blx 0x100429F0` — a real preemptive scheduler, not a superloop.
Per-module timers via `kal_create_timer @0x10033B68`.

**Task-config table** @`0x10064430`: 108 × 24 B records; **41 created**
(`entry != 0xF0F0F0F0`), 67 not. Created set includes the full GSM chain
(`L1, L1_2, RR, MM, CC, CISS, SMS, SIM, SIM_2, L4, RATCM`), `MMI, GDI,
GDC, AUDIO, MED, VIDEO, BT, FMR, USB, FT/FTC/FMT, VFILE…`.
**Not created:** `TCPIP, SOC, WAP, PPP, DATA, MMS, NMS…` — the GPRS data
plane is absent from this build (see §9). Only 3 created tasks have
primary-image entries; the rest live in ALICE_2/sec-main descriptor stubs
(20-byte structs in sec-main RAM — follow word0, never transcribe a stub).

### 6.3 Embedded images — all decompressed byte-exact (V)

Primary inventory (gap-close run): **3,637 functions** (3,259 Thumb / 378
ARM), 201,782 code bytes (26.68%), 27.00% residual (mostly identified
non-code: BT patch blob, font/data tables).

| Image | Location | Output | SHA-256 |
|---|---|---|---|
| Primary MAUI | `0x1000A5B0–0x100C2FDC` (756,268 B) | carved, byte-verified | — (§3 of RESEARCH.md) |
| Sec-main (LZMA1 chunk 1) | unpacks @`0xF02684CC`, 1,470,428 B | `secmain.bin` via Unicorn-emulated MTK decoder `0x10046BF0` + retranslation `0x1002F688` | `9d303042…a32` |
| ALICE_2 (unalice chunk 3) | stream ends @`0x2B4800`, 1,571,040 B | `alice2_decomp_translated.bin` (91,816 BL + 26,544 BLX); doubles as sec-main preset dict @`0x1024C800` | `f236ca90…fcf` |
| DCMGBODY (chunk 2) | ROMINFO @`0x16CCA8` | 5/5 chunks (incl. iMelody/MIDI parser, IRQ/task code) | in `alice2_islands/MANIFEST.md` |
| Island A | primary `0x67074–0x7C507` | 15/15 chunks (13 LZMA1 + 2 stored), DSP-RAM loader input | — |
| Island B | primary `0x84BC4–0xB0F08` | 60/60 LZMA1 chunks (GIF in 1/9/41/42, glyph/language packs 44–60) | — |
| **Residual blob** | primary `0xB1B20–0xBA253` (34,611 B, entropy 7.994) | **unidentified** — not liblzma alone/raw/xz; candidate DSP patch | `61abbf4a…8cbe0` |

Key method note: stock liblzma fails on sec-main even with the correct
dict (DATA_ERROR @75 B; zero-dict control @361 B) — the MTK decoder's
own emulation is required. The earlier “HW preset-dict dump” path read
the wrong (never-read) RAM segment and is superseded (§14 errata in
`RESEARCH.md`).

### 6.4 Filesystem, FTL, NVRAM (V)

Internal flash `0x2B5000–0x2FE000`: **75 blocks × 4 KiB**, 32 B headers
(`u16 seq`, type byte @+3: `0xFF` free, `0x39` forming, `0x3D/0x7D/0xBD`
valid stages, `0xFD` GC'd, `0x21/29/31` meta), 7×512 B logical sectors per
block → **FAT12** volume (`@BT`, `@SMSSIMCUST` SMS store, `NVRAM/`,
games/photos). NVRAM is LID-addressed (defaults table primary
`0x100C13B0`); phonebook/SMS store `MP0C_003` (44,000 B) semantics still
unknown. Values (IMEI/RF/BD_ADDR) are device-unique secrets — structure
only, redacted in all outputs (1,314 NVRAM strings redacted; 11 field-name
rows allowlisted).

### 6.5 GSM stack — mapped boundary (V, `RESEARCH.md` §8)

Created GSM tasks (§6.2) with handlers in ALICE_2/sec-main behind
descriptor stubs. Dispatch evidence: CC `{0x343,0x342,0x33F,0x344,0x32A,
0x3CFA,0x1BEB}`, MM `0x2BF–0x2EE`, CISS `0x389–0x392`, RATCM
`0x1D98–0x1DE0`, SMS `0x3EE–0x405`. **LAPDm resolved:** stock builders in
sec-main (generic formatter `0xF030C86C`, UI sender `0xF02772D0`,
SABM/DISC `0xF02CA7D0`) — wire-constant search succeeds where string
search failed. SIM/USIM: A3/A8 (COMP128/AES) live **on-card** — tables
proven absent from all corpora. No DSP binary in any plaintext corpus.
Transcription backlog T-01…T-54 (6 phases: infra → SIM → RR+LAPDm →
MM/CC/SMS → RATCM/L4 → L1/DSP) is defined but bodies are **not yet
transcribed**. OsmocomBB layer23 is the reference mapping once re-cloned.

### 6.6 Media/UI strings and assets (V)

33,148 ASCII strings (redacted corpus regenerated deterministically);
GIF/JPEG/WAV assets live in **decompressed sec-main** (dest-relative
`0x10ED90/0x111E2C/0x129E30`), not at flash offsets. Indic shaping
tables (~200 KiB) + Island-B language packs (chunks 52–60) back the
7-language read/write marketing. Stock UI vocabulary is in sec-main
(~1 MiB: WGUI, font engine, MP3/AAC/AMR/WAV parsers, video, BT SCO).

### 6.7 Engineering/dial codes (S/U — generic MAUI, not all verified on A3)

Common MTK MAUI codes from the LPC wiki: `*#8375#` software version,
`*#357#` hardware version, `*#66*#` factory mode, `*#33778#` serial,
`*#0xxx#` language switch by country code, `*#63342835#` easter egg.
**Warning:** the “high-speed SIM mode” engineer-menu bricking trick is
documented only for MT6225-class phones; do not experiment on this unit
without a verified backup. Treat all codes as unverified-for-A3 until
probed from the dump's SSC string table.

---

## 7. Subsystem status in this repo's custom firmware (BareOS)

Independent bare-metal implementation driven by the RE above (not a stock
clone): 4-layer rule `boot/hal/services/main.c` enforced by
`firmware/tools/check_layers.py`; FreeRTOS ARM7EJ-S port in `firmware/kernel/`.

| Subsystem | Stock | Custom FW | Status |
|---|---|---|---|
| Boot/GFH slot, RTC latch, clocks/MPLL | §6.1 | `fw_flash_gfh.bin` | **HW-verified** |
| LCD (both panels), backlight, keypad, torch (GPIO1) | §5.2/5.3 | `hal/lcd.c`, `hal/keypad`, `hal/torch.c` | **HW-verified** |
| USB CDC console (v2 debug) | stock composite CDC+MSC, DMA/IRQ | polled CDC PID `0x0003`, `lava_dbg.py` | **HW-verified** |
| SD FAT32 | VFILE/FTC/FMT tasks | PIO read; root-only, 512 B head (no chain walk) | **HW-verified (limited)** |
| Internal FTL/FAT12 | §6.4 | read-only `nor_ftl_read_file()` | Host-verified, console-only |
| NOR erase/program | SFI wrappers `0x1003A564/584` | returns −1 (disabled) | **Missing** — settings RAM-only |
| Audio amp beep | PMU SPK | amp-toggle square wave | HW-verified (non-PCM) |
| PCM audio (`audio_pcm.c`, WAV) | PcmSink→DPRAM (§5.5) | in-tree, Phase-0 HW gate pending | **Experimental** |
| FM transport | internal FSPI | init table + transport, chip silent | Partial (power seq pending) |
| Camera | GC6133/GC6153 tables | probe-only (`cam10`) | **Missing driver** |
| Bluetooth transport+patch | BTIF+patch+HCI script | `btpatch` wired, RX verdict pending | Partial |
| BT host stack | L2CAP/RFCOMM/A2DP/HFP… | — | **Missing** |
| GSM L1/L2/L3 + SIM | §6.5 | LAPDm L2 framing only, no L1 transport, no SIM driver | **Missing (largest gap)** |
| I²C HW transfer | helper `0x1004903C` | driver exists, full reg map U | Partial |

Build artifacts: `fw_flash_gfh.bin` (main XIP, FreeRTOS+UI), `fw_ram.bin`
(10 KB SRAM bring-up — test here first), `fw_ram_sched.bin`,
`fw_superloop_gfh.bin`, `fw_dump_gfh.bin`. Host simulator renders the real
UI (79 screenshots). See `docs/BUILD_AND_FLASH.md`.

---

## 8. Flashing, BROM tooling, and the wider ecosystem

### 8.1 BROM protocol (V + public tooling)

- Enter USBDL: power off, hold `0` or `*`, plug USB → `0E8D:0003`.
- Sync `A0 0A 50 05` (device replies complemented/ incremented bytes) →
  dispatcher. Basic BROM commands: `bl_ver, connect, show_flash, reboot,
  get_meid, read16/32, legacy_read, send_da, auto_da, jump_da, simple_da`.
- **ilyakurdyukov/mediatek_flash** (Linux, MT6260/MT6261 only): wraps the
  above + a `payload` DA stub for `flash_id/read_flash/erase_flash/
  write_flash`. USB-serial mode needs
  `echo 0e8d 0003 | tee /sys/bus/usb-serial/drivers/generic/new_id`;
  libusb mode is preferred. Vendored in this repo (`mediatek_flash/`,
  `lava_flasher.py` TUI: SRAM boot `[2]`, NOR backup, XIP-slot flash/restore).
- udev rule (both Spreadtrum `1782:4d00` and MTK `0e8d:0003`, mode 0666)
  avoids sudo. ModemManager must be told to ignore `0e8d:0003`
  (`ID_MM_DEVICE_IGNORE=1`) or it will grab the port.

### 8.2 Prior art (with relevance caveats)

| Project | What | Relevance to A3 |
|---|---|---|
| **xobs/fernly** (Fernvale) | Bare-metal research OS + USB loader for MT6260-class (Fernvale board); rich memory map in its README | Shared register map/bootloader tricks; **different board** — pinmux/panel/clocks differ. `sddma`/camera lessons in this repo came partly from here |
| **donnm/mtk_fw_tools `unalice.py`** | ALICE chunk decompressor | **Essential** — produced ALICE_2 here |
| **Wiz-IO/wizio-mtk** | PlatformIO/Arduino bare-metal (no GSM) for MT6261/MT250x | Shows bare-metal ceiling without modem stack |
| **OsmocomBB MT6261 page** | Initial support notes for open GSM baseband | GSM transcription reference (§6.5); fernly loader needs RAM adjustment for this chip |
| **MTKClient** (bkerler) | Python tools for many MTK chipsets | Primarily modern Android MTK; the 6261 feature-phone BROM dialect here is the mediatek_flash one — verify before assuming |
| Firmware-site “SP Flash Tool / Android_scatter.txt” guides | Generic copy-paste flash-file pages | **Misleading for this platform** — a 4 MB MAUI feature phone has no Android scatter layout. Use the BROM/GFH path above |

### 8.3 Safe flashing workflow (this repo)

1. Verify a full 4 MB backup (`dump.bin`, hash above) before anything.
2. Test in SRAM first (`fw_ram.bin` via `lava_flasher.py [2]`).
3. Flash XIP images only into `0x00A000–0x2B5000` with `sig=0` GFH.
4. Never touch `0x000000–0x00A000` (signed bootloaders — no re-signing
   possible) or `0x2B5000–0x300000` (FTL/NVRAM/calibration).

---

## 9. Discrepancy table — marketing vs silicon vs this unit

| Claim | Source | Reality (V/H) |
|---|---|---|
| Bluetooth v2.0 | Aggregators | **BT 3.0 BR/EDR** integrated core (wiki/datasheet + BTIF patch evidence). No BLE on any account |
| GPRS/EDGE “Yes” | Some aggregators | Official Lava Torch page: **No/No**. SoC is Class-12-capable, but this MAUI build never creates `TCPIP/SOC/WAP/PPP` tasks → **no data plane in practice** |
| “32 MB RAM / 32 MB ROM” | BajajFinserv etc. | Wrong. **4 MB PSRAM + 4 MB SPI-NOR** on this unit; “32 GB” is the microSD ceiling |
| “4 MB RAM, 32 MB ROM” | Flipkart (Torch) | Half-right at best — likely conflates flash sizes across variants (§2.2). Check per-unit JEDEC |
| Vibration “Yes” | Official/retail | **No motor populated** on the 2019 unit (H, ×2). LDO works; nothing to vibrate |
| Display 1.77″ vs 1.8″ | Aggregators vs official | Same 128×160 panel, rounding (4.5 cm vs 4.6 cm diagonal marketing) |
| Flash 4 MB vs 3 MB | This unit vs Torch dumps | **Both exist** across variants (MT6261D-class 4 MB vs MT6261M-class 3 MB reads). Do not cross-flash blindly |
| Camera “0.3 MP” | All retail | Consistent with GC6133/GC6153-class VGA sensors; exact fit per variant U (§5.5) |
| Price ₹949–1,295 | Many sites, 2019–2026 | A moving street price for a long-lived ₹1k platform, not one launch price |

---

## 10. Open questions and next hardware probes (ordered)

From `RESEARCH.md` §11/§15 and `docs/HW_PROBES.md` — none need denylisted
register pokes; full `DENY_WRITE` safety table is mirrored host+device:

1. **`cam10`** — I²C `STA0C` busy/done waveform polarity; confirm
   GC6133 (`0xBA`) / GC6153 (`0x61:0x53`) vs stuck-low SDA. Gates the
   camera driver.
2. **`fmprobe`** — does the transcribed ALICE_2 PMU power sequence wake
   FSPI regs `0x60/0x64/0x84` with non-zero readbacks (headset inserted)?
3. **Panel ID** — 30 s: boot log / `state lcdid` (`89F0` ST7735S vs `9108`
   GC9106). GPIO47 must be read via `lcd_read_gpio47()` (runtime-muxed).
4. **`btpatch down` / `btnvr`** — Command-Complete events after patch?
   Is `BTIF_CTRL` RXIE or DMA ch15/16 required? Does `MP33_004` exist in
   this unit's FTL?
5. **`audafe 1`** — AFE digital/DAC power-up at `0x82CD0000` on HW
   (gates `audio_pcm` Phase 0/1 in `AUDIO_RESEARCH.md` §7–8).
6. **`sddma`** chan/ctrl sweep → `match=1` vs PIO promotes SD DMA;
   PIO remains production until then.
7. **Static:** Island-B residual blob (34,611 B) encoding; primary
   residual code clusters (`0x1004D968`, `0x1006176C`, `0x10040CD0`);
   GSM body byte-verification against regenerated images, then
   transcription T-01…T-54; FTL `MP0C_003` semantics; NOR erase wrapper.

**Accepted never-recoverable:** MTK signing key, per-device
IMEI/calibration/BD_ADDR values, original source/build system, DSP
microcode beyond MMIO evidence.

---

## 11. Sources and reproducibility

**Local (primary evidence, this repo):** `dump.bin` + `brom.bin`
(SHA-256 re-verified 2026-12-13, §4), `RESEARCH.md` (consolidated
campaign), `AUDIO_RESEARCH.md`, `SD_RESEARCH.md`, `docs/STOCK_RE.md`
(1,585 lines, waves 1–19), `docs/FLASH_MAP.md`, `docs/HARDWARE_NOTES.md`,
`docs/BUILD_AND_FLASH.md`, `docs/HW_PROBES.md`, `docs/DESIGN.md`,
`docs/SCHEDULER.md`. Regeneration commands: `RESEARCH.md` §17
(alice2 regen, Unicorn sec-main, primary sweep, BROM inventory,
assets/strings — all deterministic with asserted hashes).

**Web (fetched 2026-12-13):**

- Lava official, A3 Torch specs — <https://lavamobiles.com/featurephones/a3-torch>
- GadgetsNow, Lava A3 (launch Apr 2019, ₹949, full spec table) — <https://gadgetsnow.indiatimes.com/mobile-phones/lava-a3>
- Legacy Portable Computing Wiki, MT6261 — <https://lpcwiki.miraheze.org/wiki/MTK_systems-on-chip/MT6261>
- LPC Wiki, MediaTek MAUI — <https://lpcwiki.miraheze.org/wiki/MediaTek_MAUI>
- ilyakurdyukov/mediatek_flash README (BROM commands, udev, payload) — <https://github.com/ilyakurdyukov/mediatek_flash>
- xobs/fernly README (Fernvale memory map, loader, udev/ModemManager notes) — <https://github.com/xobs/fernly>
- Search-indexed: MT6261D/MT6261M datasheet briefs (quad-band, GPRS
  Class 12), A3 Vibe/Torch/King listings and firmware filenames
  (ZB1803/MT6261, 3 MB vs 4 MB reads), OsmocomBB MT6261 page,
  wizio-mtk PlatformIO page. Aggregator prices/specs are treated as
  claims to be checked (§9), never as ground truth.

---

## Appendix A — Peripheral register bases (MAUI primary census + Fernly map)

| Base | Block | | Base | Block |
|---|---|---|---|---|
| `0xA0010000` | CONFIG/power | | `0xA0130000` | MSDC0 (SD1) |
| `0xA0020000` | GPIO | | `0xA0140000` | SFI serial flash |
| `0xA0030000` | WDT | | `0xA0260000` | FSPI (internal FM) |
| `0xA0060000` | IRQ controller | | `0xA0420000` | Camera interface |
| `0xA0070000` | GDMA | | `0xA0450000` | LCD (SIF @+0xF80/90) |
| `0xA008–0xA00A0000` | UART1–3 | | `0xA0700000` | PMU (SPK @`0xA0700D00`) |
| `0xA00B0000` | BTIF | | `0xA0710000` | RTC |
| `0xA00C0000` | GPT timers | | `0xA0720000` | Analog baseband cfg |
| `0xA00D0000` | Keypad scanner | | `0xA0900000` | USB (MUSB) |
| `0xA00F/10 0000` | SIM1/SIM2 | | `0x82000000–82CFFFFF` | Modem/DSP (DPRAM, AFE) |
| `0xA0110000` | SEJ/CHE security | | `0x83000000+` | Modem peripherals (TDMA @`0x83020000`) |
| `0xA0120000` | I²C (HW SCCB) | | `0xFFF00000` | BootROM (64 KB mirror) |

## Appendix B — Inventory counts (evidence scale)

| Artifact | Count |
|---|---|
| BROM/BL1/EXT functions | 1,238 (BROM 686 / EXT 424 / BL1 128) |
| Primary MAUI functions | 3,637 (gap-close; Run-1 lower bound was 1,411) |
| Sec-main / ALICE_2 | 1,470,428 B / 1,571,040 B, byte-exact |
| DCMGBODY / Island A / Island B | 5/5 · 15/15 · 60/60 chunks |
| ASCII strings corpus | 33,148 rows (NVRAM redacted) |
| GSM backlog | T-01…T-54, 6 phases, bodies located not transcribed |
