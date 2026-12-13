# Lava A3 / MT6261 — Exhaustive Internet Sweep

**Date:** 2026-12-13 · **Method:** ~45 web searches, direct fetches, GitHub/
Archive.org API queries, and local inspection of downloaded artifacts
(full datasheets, 3 firmware dumps, a BootROM dump). Everything below was
actually fetched/inspected unless marked *(index-only)*. Ephemeral copies:
`/tmp/opencode/sweep/` (datasheet texts, dumps), `/tmp/opencode/deep_research/`
(DZ09 clone, MT6261D brief text).

This supersedes/extends `DEEP_INTERNET_RESEARCH.md` (missing-items) and
`GSM_RESEARCH.md`. Items are tagged **USE NOW** / **USE WITH CARE** /
**GATED** / **LEAD**.

---

## 1. Silicon documentation — the full datasheets are FREE

Internet Archive collection **`mediatek_202304`** (2023-04-27) contains the
complete register-level datasheets previously thought gated:

| Document | Pages | Archive file |
|---|---|---|
| MT6261D Data Sheet v0.4 (2014-03-06) | 496 | `MT6261D Data Sheet_v0.4.pdf` (27.3 MB) + `_djvu.txt` (887 KB) |
| MT6261M Data Sheet v1.0 | ~470 | `MT6261M Data_Sheet_v1.0.pdf` (25.1 MB) + txt |
| MT6261A Data Sheet v0.2 | ~470 | `MT6261A Data Sheet_v0.2.pdf` (25.3 MB) + txt |
| MT6261D Technical Brief v1.01 (85 pp.) | 85 | same collection (already used) |

Local text copies: `/tmp/opencode/sweep/MT6261*_datasheet_*.txt` (OCR —
register *names/addresses* reliable, prose noisy; verify against PDF).

### 1.1 Register maps extracted (fill local gaps)

**I²C/SCCB controller** (`0xA0120000`, datasheet §3.10) — directly unblocks
`cam10`:
`DATA_PORT +0x00` (FIFO, slave addr must be set first), `SLAVE_ADDR +0x04`
(reset `0x00BF`, bit0 = R/W), `INTR_MASK +0x08`, `INTR_STAT +0x0C`
(write-1-to-clear), `CONTROL +0x10`, `TRANSFER_LEN +0x14`,
`TRANSAC_LEN +0x18`, `DELAY_LEN +0x1C`, **`TIMING +0x20`** (LS/FS:
half-pulse = `(step_cnt_div−1)×(sample_cnt_div+1)/13 MHz` — the exact
formula behind the local `+0x20` waveform sampling plan),
`START +0x24`, `FIFO_STAT +0x30`, `FIFO_ADDR_CLR +0x38`, `IO_CONFIG +0x40`
(normal vs open-drain wired-AND), `HS_CONFIG +0x48` (same timing formula),
`TRANSFER_LEN2 +0x6C`, `TIMEOUT +0x74`. Second controller (1.8 V) at
`0xA02A0000` (§3.11). This explains local probe values (TX div-1=32/presc-1=1
→ `+0x20`; RX masked-0/presc-1=7 → `+0x48`).

**MSDC0** (`0xA0130000`, §3.16): `MSDC_CFG +0x00` (upper 16 bits via 16-bit
APB), `MSDC_STA +0x04`, `MSDC_INT +0x08`, `MSDC_PS +0x0C` (card detect:
pull-up INS pin, status after 32 controller-clock cycles), `MSDC_DAT +0x10`
(32-bit FIFO), `MSDC_IOCON +0x14`, `MSDC_IOCON1 +0x18`, `SDC_CFG +0x20`,
`SDC_CMD +0x24`, `SDC_ARG +0x28`, `SDC_STA +0x2C`, `SDC_RESP0..3 +0x30..3C`,
`SDC_CMDSTA +0x40`, `SDC_DATSTA +0x44`… (datasheet §3.17 = MSDC1 @`0xA0270000`).
Cross-checks `hal/sd.c` and the `sddma` promotion work.

**FM:** datasheet §2.9 — FM receiver block with **FSPI host interface
(SPI slave) for FM HCI control** (fig. 16 top-level), RDS/RBDS with large
internal buffers; sensitivity/current tables 41/42 (p.111). Analog specs
only — no FSPI register map in the brief (check D v0.4 §2.5/2.6 ABB/PMU
chapters in the PDF for reg-level FM control; OCR text search for "FSPI"
only hits pin/block descriptions, so the reg map may live in a separate
FM HCI spec — still missing, see §7).

**Variant facts from full datasheets:** MT6261D = "GSM/GPRS/**EDGE-RX**"
(title) with SAW-less integrated RF transceiver (brief §1.3); package
TFBGA 145-ball 8.1×7.6 mm; ordering lists **MT6261DA/A = non-security
version**. LPC-wiki trivia (newly fetched): on MT6261A, **GPIO4–9 are
allocated to the serial-flash interface**, so D(A)/M(A) cannot add a
second SPI flash besides the in-package one. Lava ZB1803's discrete
Winbond `EF7016` therefore implies an **A-family board design** (external
flash) regardless of CM2's "MT6261DA" labels — CM2 CPU-type strings are
tool-side approximations. Per-unit package marking remains ground truth.

### 1.2 Only 30 bytes differ: cross-validated BootROM — **USE NOW**

RuslanZS's public MT6261 BootROM dump (`RuslanZS/MT6261_BootROM`,
`MT6261_BOOTROM.bin` + 431 KB annotated `mt6261_BootROM_Source.s`)
downloaded and compared byte-for-byte with this repo's `brom.bin`:

- **Identical except 30 bytes**, all in `0x8800–0xFC00` (local word at
  `0x8800`: ours `89 58 f0 ff…`, his `75 58 f0 ff…` — Thumb pointer
  entries in the second boundary/pointer table region).
- Conclusion: BROM code is universal MT6261; per-device variation is
  confined to that pointer/config table. His annotated disassembly source
  is a ready cross-check for this repo's `brom_boot/` inventory
  (`RESEARCH.md` §2) — diff the function tables offline.

---

## 2. Extra firmware corpora (downloaded, inspected)

All from Archive.org, all 4,194,304 B, all `SF_BOOT` + `MMM` GFH layout
at `0x0`/`0x800` identical in structure to Lava:

| Dump | Build string | SHA-256 | Why it matters |
|---|---|---|---|
| Nokia 150 (2020) TA-1235 `23GMN35VN00` v20.08.11 | `GEMINIVAL61D_PCB01_GSM_MT6261_S00.GEMINIVAL_20_08_11_P1.BIN` | `61ece6bc…253c` | **Series 30+ on MT6261D** — MaUI-customised GSM stack; IMEI/NVRAM wiped by uploader. Diff vs Lava = what Nokia/HMD changed in MAUI (GSM bodies, UI) |
| U8 smartwatch clone (Wish) | `UMEOX61D_BT_11C_PCB01_GPRS_MT6261_S00.WF05X_COB-7735S-ZJD-QCY-HLC-V08_143…` | `b9cb9dad…53c` | **11C branch + ST7735S panel + GPRS-labelled build** — closest cousin to Lava (same panel family, same branch). Task-table diff can settle whether GPRS tasks are created in GPRS-labelled builds |
| Kids watch | `GPLUS61A_11C_NX9_PCB01_GPRS_MT6261_S00.YJ_MY658_COB_61D_JXD9307_SOS_XYX_RQ…` | `464b924e…ad48` | Same `GPLUS61A_11C_NX9` project family as DZ09's stock firmware |

⚠️ Raw string counts across dumps are meaningless (ALICE compression) —
the useful operation is per-dump `unalice` + task-table parse, as done for
Lava. Recommended as the next analysis step (each ~1 h with existing tools).

Also catalogued: Archive.org search `MT6261` = exactly these items +
the datasheet collection + a YouTube startup-sound grab. GitHub repo
search `ZB1803` = **0 hits** (this repo, `BlueTheBoss/re-mt6261`, is the
only Lava A3 MT6261 project indexed — it surfaced under `MT6261+Lava`).

---

## 3. Tools ecosystem (updated)

| Tool | What | Status for Lava A3 |
|---|---|---|
| **MTreader** (Luxferre, <100 SLOC Python, public domain) | Blob-free BROM ROM reader: sets BOOT_ENG `0xA0510000=3` → ROM mapped at `0x10000000`, reads via BROM. Sources: mtk-open-tools, platform-quectel, fernly + author's FlashTool USB traces | **USE NOW** — simplest independent dump path; tested on MT6261D/M handsets. (Archived 2026-08 per GitLab — code still cloneable) |
| **MTBoss** (2026) | DA-less BROM SFI read/write/erase (see `DEEP_INTERNET_RESEARCH.md` §1.1) | **USE NOW** for erase/program |
| **EndemansetNEW Nokia-Firmware-Dumper** | `dump_mtk_nokia.py` (BROM handshake, auto 4/8/16 MB boundary detect) + `clean_mtk_dump.py` (BE→LE word-swap, IMEI scrub, FAT/NVRAM wipe 0x210000 on Nokia layout) | **USE WITH CARE** — Nokia S30+ layouts differ (wipe offset differs from Lava's 0x2B5000); dumper logic is a good second implementation to cross-check `mediatek_flash` |
| **mtkclient** (bkerler + forks jd1/emtee40/…) | `mt6261_payload.bin`, brom_config `dacode=0x6261, iot=True, cmd_handler=0x700061F6`; usage: `mtk.py rf flash.bin --iot` | **USE NOW** (canonical repo; forks are mirrors) |
| **mediatek_flash** (ilyakurdyukov) | Linux BROM dumper + payload DA (vendored here) | In use |
| **mtek-hack-hack/mtk-open-tools** | `da-dump.py`, `mtk-bootloader-tool.py` (2 files) | **LEAD** — earliest public BROM/DA research; mtreader's source |
| **platform-quectel MT6261.py** (Wiz-IO) | FlashTool DA layout constants: stage1 SRAM `0x70007000` (0x718 B), stage2 PSRAM `0x10020000` (0x1E5C8 B) | **USE NOW** as DA-address reference |
| **fernly lineage** | xobs (main), **isogashii@fernly6261**, **urjaman@fernly6261** (load @0x70000000), sodnpoo@mt6261, gbryant (flashrom W25Q32JV fork + chunked dump scripts), **atipls/fernly "MT6261DA modifications"** (prebuilt stage1/firmware bins), **ClausNC3/MTK-fernly** (dumps/, `dump-flash-usb-6261.S`, load scripts) | **USE NOW** — atipls DA-notes + ClausNC3 dump/S scripts are new since last sweep |
| **FlashTool v5.1420+ / dz09.cfg / gt08s.cfg** | Windows scatter flashing (DZ09 howto.pdf in repo) | Reference only |
| CM2/Miracle/Chimera (commercial) | Repair-shop tools for DA builds | Not needed if BROM path works |

---

## 4. SDKs and driver codebases

| Source | Content | Verdict |
|---|---|---|
| **DZ09 + MT6261_OS** (known) | Full HAL reg headers/drivers, `sf.c` NOR, `afe.c`, `dpram.h` | Primary reference (already mined) |
| **Quectel M66 OpenCPU GS3 SDK V2.5** — mirrored at `qwerty13/M66_OpenCPU_GS3_SDK_V2.5_VSCode` (official V2.6 via Quectel forum SharePoint) | `include/ql_*.h` (gpio/uart/spi/iic/adc/pwm/power/fs/timer/socket/gprs…) + **`ril/src/*.c` full RIL implementations** (`ril_network`, `ril_sim`, `ril_sms`, `ril_telephony`, `ril_audio`, `ril_bluetooth`, `ril_urc`, `ril_atResponse`…) + examples | **USE NOW** — the RIL sources show exactly how M66's MT6261 core drives its modem over AT (`Ql_RIL_SendATCmd` + response parsers e.g. `AT+CSQ`); best public semantics for Lava's ATCI/L4 layer. Core stack itself is binary (`libs/`) |
| Wiz-IO Arduino-Quectel-M66 + platform-quectel | Arduino port on OpenCPU (needs `M66FAR01A12BT` firmware) | Reference |
| Logicrom SDK (known) | `modem.h` API + headers (MT6261 modules) | Reference |
| **LuatOS / Air724UG** | ⚠️ **Correction:** Air724UG is UIS8910 (Cat-1), *not* MT6261. The GC6153 init table from Luat docs remains valid as *sensor-level* data (same GalaxyMicro part on RDA8910 boards), but no MT6261 drivers exist there | Sensor table only |
| wizio-mtk / framework-wizio-mtk | PlatformIO bare-metal (no GSM), board JSONs | Reference |

---

## 5. Hardware/schematic sources

| Source | Status |
|---|---|
| **eefocus MT6261 smartwatch SCH+PCB (PADS 9.5, 4-layer, mass-produced 2014)** — `MT6261 SCH.zip` + `MT6261_PCB.zip` | **GATED** (login-gated download; page inspected). A complete MT6261 reference board: RF, power, LCM sections — the closest thing to a public MT6261 reference design |
| whycan `mt6260_ref_sch.pdf` | Public PDF but **MT6260** reference (RF/BB/ABB sheets, external LNA, VCTCXO) — pattern reference only |
| HalabTech ZB1803 / Lava A3 schematics zips | **GATED** (member) — still the only Lava-specific schematics known |
| SIM800L (MT6261) Hardware Design V1.01 (SimCom public PDF) | **USE NOW** for pin-level details: 88-pin LGA, PWRKEY (pull low ≥1 s), KBC/KBR 5×5×2 matrix (KBC0 must be high at power-on), PCM_CLK/OUT/SYNC/IN, SIM_DET, FM_ANTP, ISINK0/1, NETLIGHT, VDD_EXT 2.8 V, ADC, antenna matching (R101/C101/C102/D101) |
| DZ09 PCB photos (`PCB_back.jpg`) | In repo |
| LPC wiki MT6261 page (updated 2026-12-12) | **USE NOW** — variant phone lists: **MT6261DA** (~20 models: Maxcom MM720, Motorola moto a10, Saregama Carvaan CM182, Servo BM111, Uniwa 8XR, MKtel L2/M14, K-Touch L580…), **MT6261M** (Philips E106/E103, Tambo A1800 series, Fly Ezzy 7/8, Intex Eco 102+/106+…), MT6261MA (Maxcom MM35D, Olympia Style, Tozed ZLT-G20). Lava absent (list sources: mtreader, device-detector, tekbuster) |

---

## 6. Community / historical record

- **sodnpoo (Lee)** — U8Plus teardown + UART/JTAG pads, MT6261 fernly port, vibration-motor BROM dump (44 KB) — the BROM-protection + load-address story (`DEEP_INTERNET_RESEARCH.md` §1.6).
- **kosagi forum (jimparis)** — MT6261 UART hunt, vibration-motor output found first there (via sodnpoo's account) — *(index-only, forum may be defunct)*.
- **XDA DZ09 thread** (300+ pp.) — variant chaos (MT6261 vs 6261DA vs MT6260A firmwares), `*#66*#` factory code anecdote, scatter-config swaps. Useful as a warning catalogue of cross-variant flashing failures.
- **Hackaday/CNX U8 & No.1 D3 teardowns** (2015-16) — board photos, VCOM/USB behaviour notes.
- **16rd.com (Chinese)** — MT6261 reference-design posts, GC6133 datasheet/guide (gated), MAUI 11C branch chatter (`bmt_task_main.c`, `PwronCharger.c` CLs confirming Lava's 11C lineage).
- **Series 30+ context** — Nokia 108/220/215/130/150 etc. on MT6261 MAUI (LPC wiki + Wikipedia): S30+ = customised MAUI; post-2020 S30+ moved to Unisoc/Mocor. The Nokia 150 dump (§2) is the concrete artifact.

---

## 7. Corrections & new negatives

1. **Air724UG ≠ MT6261** (UIS8910/RDA8910) — LuatOS docs are *not* an MT6261 SDK. GC6153 table remains sensor-valid.
2. **BROM is universal** — only 30 bytes differ between independent dumps (§1.2); earlier "per-device BROM" framing unnecessary.
3. **FM FSPI register map**: not in the 85-pp brief; full datasheet §2.9 gives analog specs + "FSPI host interface (SPI slave)" block only. Public FSPI reg map **still missing** — ALICE_2 transcription remains the path.
4. **No ZB1803 anything on GitHub** (0 repo hits) besides this project; no Lava A3 teardown/FCC filing found.
5. **eefocus schematic** download is login-walled (page + filenames confirmed, bytes not retrieved).
6. Unite4buy-style aggregator SoC specs (0.53 GHz etc.) are bogus — ignore.

## 8. Recommended actions (priority order)

1. **Diff the three new dumps against Lava** (unalice → task tables):
   settles (a) GPRS-task creation in GPRS-branded builds, (b) GSM body
   boundaries via cross-build function matching, (c) Nokia S30+ deltas.
2. **Mine the full D/M/A datasheets** (PDFs on Archive.org) into
   `docs/` register notes — I²C timing for `cam10`, MSDC DMA fields for
   `sddma`, PMU/ABB chapters for FM/AFE power sequences.
3. **Cross-check `brom_boot/` inventory** against Ruslan's annotated
   `mt6261_BootROM_Source.s`.
4. **Vendor references**: clone MTreader, M66 OpenCPU SDK (RIL sources),
   atipls/fernly, ClausNC3/MTK-fernly into `refs/` (gitignored).
5. **Try eefocus schematic** via a registered account if board-level
   answers (camera pullups, vibrator, RF front-end) are needed without
   HalabTech membership.
6. **MTreader as second dump path** to validate `mediatek_flash` reads
   byte-for-byte before any NOR-write work (with MTBoss).

## 9. Source index (all fetched/inspected 2026-12-13)

- Archive.org `mediatek_202304` (MT6261D/M/A datasheets + brief) — <https://archive.org/details/mediatek_202304>
- Archive.org `nokia150-2020-ta-1235-firmware-dump`, `mt6261_kids_watch` — <https://archive.org/details/nokia150-2020-ta-1235-firmware-dump>, <https://archive.org/details/mt6261_kids_watch>
- RuslanZS/MT6261_BootROM — <https://github.com/RuslanZS/MT6261_BootROM>
- EndemansetNEW/Nokia-Firmware-Dumper-for-MediaTek-S30-Nokia-Devices — <https://github.com/EndemansetNEW/Nokia-Firmware-Dumper-for-MediaTek-S30-Nokia-Devices>
- luxferre/mtreader + mtboss — <https://code.luxferre.top/luxferre/mtreader>, <https://code.luxferre.top/luxferre/mtboss>
- mtek-hack-hack/mtk-open-tools — <https://github.com/mtek-hack-hack/mtk-open-tools>
- qwerty13/M66_OpenCPU_GS3_SDK_V2.5_VSCode — <https://github.com/qwerty13/M66_OpenCPU_GS3_SDK_V2.5_VSCode>; Wiz-IO/Arduino-Quectel-M66, Wiz-IO/platform-quectel
- atipls/fernly, ClausNC3/MTK-fernly, gbryant/sylvania-mt6261, sodnpoo writeup — GitHub / <https://sodnpoo.com/posts.xml/mediatek_mt6261_rom_dumping_via_the_vibration_motor.xml>
- eefocus MT6261 schematic/PCB (2017) — <https://www.eefocus.com/circuit/1120734.html>; whycan MT6260 ref sch — <http://whycan.com/files/members/3/mt6260_ref_sch.pdf>
- LPC Wiki MT6261 (rev. 2026-12-12) — <https://lpcwiki.miraheze.org/wiki/MTK_systems-on-chip/MT6261>
- SimCom SIM800L (MT6261) Hardware Design V1.01 — <https://simcom.ee/documents/SIM800L/SIM800L%28MT6261%29_Hardware%20Design_V1.01.pdf>
- bkerler/mtkclient (`--iot` MT6261 mode) — <https://github.com/bkerler/mtkclient>
