# Lava A3 (MT6261) — Deep Internet Research: The Missing Pieces

**Date:** 2026-12-13 · **Scope:** everything the local campaign
(`RESEARCH.md`, `AUDIO_RESEARCH.md`, `SD_RESEARCH.md`, `COMPREHENSIVE_RESEARCH.md`)
left open, checked against the public internet. Each item is marked
**FOUND** (usable now), **PARTIAL** (usable with adaptation), **GATED**
(exists, paywall/login), or **STILL MISSING** (no public source found).

> Method: ~30 web searches + direct fetches/clones. Key artifacts were
> downloaded and inspected locally: the MT6261D Technical Brief (85 pp.),
> the DZ09/RuslanZS MT6261 driver codebase, `mtk_sign` source, and the
> MTBoss 2026 flasher + its algorithm doc. Ephemeral copies are under
> `/tmp/opencode/deep_research/` — re-clone from the URLs in §8 for permanence.

---

## 1. Headline finds (things missing locally, now filled)

### 1.1 MTBoss (2026) — DA-less BROM SPI-NOR flasher — **FOUND, fills the NOR erase/program gap**

`code.luxferre.top/luxferre/mtboss` (Go, public domain, by Luxferre, 2026):
reads/writes/erases/identifies SPI NOR on MT6261 (tested on Maxcom MM817,
DZ09) by driving the SFI controller (`0xA0140000`) directly through native
BootROM commands — **no Download Agent needed**:

- Handshake: sync `0xA0` → `0x5F`, then `0A 50 05` → ACK `F5 AF FA`
  (matches this repo's BROM sync analysis).
- BROM register access: `0xA2` (read16), `0xD2` (write16), `0xD1` (read32),
  `0xD4` (write32) — e.g. chip ID from `0x80000008` = `0x6261`, watchdog
  disable `0xA0030000=0x2200`, USBDL enable `0xA0700A28=0x8000`, boot-engine
  map mode 2 (`0xA0510000=2` → flash mapped at `0x0` for verify reads).
- SFI MAC-mode sequence (the load-bearing detail): payload
  `[cmd][3-byte BE addr][data]` → **SFI_GPRAM** (`0xA0140800`, 160 B) →
  mask AHB ch2 in `SFI_MISC_CTL3` (+0x44 bit9) → write `SFI_MAC_CTL`
  (`MAC_SEL` bit28 | `MAC_EN` bit3) **before** setting `SFI_MAC_OUTL/INL`
  (reversed order silently transmits 0 bytes — documented gotcha) →
  `SFI_TRIG` bit2 → poll `WIP_READY`. Payloads chunked to **64 B** to fit
  GPRAM; status-register unlock via volatile WREN `0x50` + SR write `0x01`;
  sector erase `0x20`, page program `0x02`, JEDEC `0x9F`; reset via
  `0xA003001C=0x1209`. Verification checklist in its doc: all PASS on MM817.

**This is exactly the host-side erase/program path this repo lacks**
(`hal/nor.c` returns −1). ⚠️ Its example flash layout is the Maxcom MM817's
— **not** Lava A3's; use the algorithm, not the layout.

### 1.2 DZ09 / MT6261_OS source — complete MT6261 driver codebase — **FOUND**

`MediatekInfo/DZ09` (GPL-2, 593 commits) + fork `RuslanZS/MT6261_OS`
(GPL-3, GT-08S/DZ09/phones) is a working custom firmware for MT6261
smartwatches with full HAL sources this repo had to reverse blind:

| File | Fills which local gap |
|---|---|
| `Source/Lib/MT6261/mt6261.h` | Register bases incl. BTIF commented variants (`0xA00B0000` vs `0xA3330000` — note both candidates for the BT DMA question), `AFE_BASE=0x82CD0000`, `DPRAM_CPU_BASE=0x82200000`, `BOOT_ENG=0xA0510000` |
| `Drivers/sfi.{h,c}` + `System/sf.{c,h}` | **On-device NOR erase/program**: `__ramfunc` `SF_Erase/SF_Write` with 4K/32K/64K erase, blank-check with partial-block save/restore, page program ≤128 B (`SFI_MAXDATALOAD`), WREN+wait-ready — the exact `.ramfunc` pattern `SD_RESEARCH.md` §8.5 prescribes. ⚠️ `DFConfigList` only contains GD25LQ64 (Gigadevice 8 MB); the Lava Winbond `EF7016` (W25Q32-class) entry (DIRECT_CTL/MISC_CTL/DLY values) must be derived from stock BL1/BROM init |
| `Drivers/afe.{h,c}`, `afe_old.c` | **AFE route-up sequences**: `AFE_DCLKCtrlSeq` + AUDIODL_CON0–15 programming (headset/speaker/headphone switch incl. ZCD, depop, DAC power-up). ⚠️ See correction in §3.1 |
| `Drivers/dpram.h` (175 KB!) | **Full DSP DPRAM register map** — DSP/MCU status mailboxes, RX/TX windows, task-status bases at `0x82200000+2*off` — far beyond this repo's mailbox-nibble poking |
| `Drivers/pmu.h`, `rtc.c`, `emi.c`, `pll.c`, `msdc.{h,c}`, `lcdif`, `kp.h`, `gpio`, `gpt`, `usb` | PMU field tables, EMI_REMAP handling, PLL, MSDC headers — cross-checks for every HAL driver here |
| `Lib/bootheader.c`, `appheader.c`, `Bootloader/sha-1.c` | GFH `FILE_INFO/BL_INFO/BROM_CFG` struct layouts (ARM_BL vs ARM_EXT_BL) matching this repo's GFH findings |

DZ09 device itself: MT6261, 4 MiB RAM, 8 MiB GD25LQ64 ROM, PCB K91-V1.1,
stock `GPLUS61A_11C_NX9_PCB01_gprs_MT6261_S00…20151212` — note the
`11C` branch tag matches this repo's `LAVA61M_2432_11C_HW`.

### 1.3 `mtk_sign` — the "signing" is just a SHA-1 trailer — **FOUND (nuance in §3.2)**

`MediatekInfo/mtk_sign` (Pascal/Lazarus, GPL-2, bundled in DZ09 as
`mtk_sign.exe`): appends `END\0` + SHA-1[20] over the whole file, writes
total size at offset `0x20`. No asymmetric key involved in the tool.
DZ09's custom bootloader chain is protected only by this trailer.

### 1.4 MT6261D Technical Brief v1.01 (2014-10-21, 85 pp.) — **FOUND**

Full MediaTek brief (leaked copy circulating publicly; cite specs, not the
document). Corrections/additions vs prior report:

- **USB 1.1 FS/LS device only** (not 2.0 — aggregator "microUSB v2.0" wrong).
- **Java hardware acceleration** in silicon (Lava build disables Java MAUI-side).
- Codecs are **software**: MPEG-4 decode 480×320@25, H.264 decode QCIF@30,
  MJPEG CIF@30 decode / QVGA@15 encode, JPEG HW baseline codec — prior
  "HW video accel" wiki claim overstates it.
- Camera input is **"MediaTek serial interface" up to VGA** — the GC61xx
  *serial/SPI* camera path, consistent with this board's SCCB+serial pins.
- BT: **spec 3.0, ROM-based stack with downloadable code patch** (explains
  the 29 KB patch), ≤4 ACL + 1 SCO/eSCO (CVSD), integrated PA 7.5 dBm,
  −95 dBm sensitivity, AFH/PTA/coexistence.
- FM: **65–108 MHz, 50 kHz step, RDS/RBDS, digital stereo demodulator**.
- Modem: GPRS **Class 12**, CS1–4, GEA1–3, AMR/EFR/FR/HR, A5/1–3, plus
  **VAMOS + SAIC** (R9 features — silicon support, unused in this build).
- Platform: 5×5 keypad controller w/ HW scanner, dual-SIM T=0/T=1 HW
  control, **16 DMA channels** (matches the GDMA chan sweep in `sddma`),
  3 UARTs @921600, 13 LDOs incl. vibrator LDO, DCXO 26 MHz w/ programmable
  cap array, 32K-crystal-removal low-power mode.
- **Mode selection (datasheet Table 16) explains the `0`-key trick:**
  `KCOL0` strapped to GND at power-on → BootROM enters **USB download mode**
  (DVDD28 = normal boot). Holding `0` grounds KCOL0. JTAG location also
  strap-selected (keypad/GPIO/camera pins; both GND = no JTAG).
- Strapping: `LSA0` selects 1.8 V vs 3.3 V serial flash; `BPI_BUS1/2`
  similar pull defaults — relevant to QPI/SPI flash modes.
- Pinmux table confirms this board exactly (SIM1 = GPIO37/38/39 mode 1;
  GPIO47 alt = LSCK0 — the panel strap is a board-level reuse).
- Ordering info: **MT6261DA/A = TFBGA 145-ball "non-security version"**
  (same package as MT6261D). See §2.1.

### 1.5 GC6153 init table (public, complete) — **FOUND**

LuatOS `disp.cameraopen_ext` documentation publishes a full GC6153
configuration: I²C addr `0x40`, **ID reg `0xF1` = `0x53`**, 240×320,
1-line SPI SDR, YUV422 U0Y1V0Y0, and a ~180-register init table
(`0xFE` bank switches, `0xF6/0xFA/0xFC` PLL/ctrl, windowing `0x02/0x03`,
exposure/gain blocks…). Cross-check against the stock ALICE_2 GC6153
table from this repo before use — but it gives `cam10`/camera.c an
independent reference and a concrete ID-read to try (`0xF1`, not just
the `0x61:0x53` pair noted locally).

GC6133: GalaxyMicro sensor, 244×328 active per the 16rd datasheet index,
SPI serial output, YUV/RGB565. Datasheet V1.01 + module design guide
V1.02 exist on 16rd.com (**GATED** — login/download), so the stock
ALICE_2 table remains the best local source for GC6133.

### 1.6 fernly MT6261 lineage — **FOUND (was only "xobs/fernly" locally)**

- `isogashii/fernly@fernly6261` — the maintained MT6261 fork (referenced
  by OsmocomBB's MT6261 page and gbryant).
- `urjaman/fernly@fernly6261` — stage1 uses Fernly's own USB serial code
  instead of ROM routines → loads at **`0x70000000`** (bottom of SRAM;
  ROM loader can't load there — its buffers live there). Key insight for
  RAM-booting on 6261's smaller SRAM.
- `sodnpoo/fernly@mt6261` + writeup — recovered the stage1 load/stack
  addresses by trial; found **BROM is protected from USB reads** and
  dumped it instead via the **vibration motor as a 1-bit DAC** to an
  Arduino (44 KB of 64 KB captured overnight; validated bit-perfect
  against the USB flash dump first). Confirms `HW=0xCB01, ID=0x6261,
  subcode=0x8000, security v5` — same ID pattern as the Lava unit.
- `gbryant/sylvania-mt6261` + flashrom fork — chunked ROM dump scripts
  (serial drops during long dumps) and **W25Q32JV support in flashrom**
  — the same JEDEC family as the Lava `EF7016`.
- Known bug: xobs/fernly issue #39 "Weird serial port shenanigans
  (MT6261 branch)" — anything touching the phone's USB serial hangs.

### 1.7 MTKClient MT6261 support — **FOUND (corrects prior caveat)**

bkerler/mtkclient ships `mt6261_payload.bin` and a brom_config entry:
`dacode=0x6261`, `name="MT6261/MT2503"`, `iot=True`,
`ctrl_buffer=0x700041A8`, `cmd_handler=0x700061F6` (matches this repo's
USBDL dispatcher `0x061F6` exactly), `DAmodes.LEGACY`. The MTK-bypass
exploits collection also lists mt6261 with kamakiri config
(`var_1=0x28`, watchdog `0xA0030000`). So MTKClient **does** speak this
chip's legacy protocol — earlier "verify before assuming" can be upgraded.

### 1.8 Firmware build catalog for the A3 family — **FOUND**

| Build | CPU label | Notes |
|---|---|---|
| `LAVA_A3_032_024_V3.0_M017_20191107_ENG_IN` | MT6261 (this unit) | Full 4 MB readback, last 1 MB erased |
| `LAVA_A3_Vibe_032_024_V1_M004_20240209_INT` | MT6261DA | CM2-listed |
| `ZB1803_INDIA_PCB01_gsm_MT6261_S00.LAVA_A3_TORCH_M_032_024_V4_M002_20250922_BGD.bin` | MT6261DA | Same ZB1803 PCB01 string; one CM2 log shows "Read Ok, 3145728 bytes" |
| `Lava_A3_Torch_MT6261_M_032_024_V4_M004_IND_250813_FMTK.zip` (6 MB) | MT6261 | IND build 2025-08-13 |
| `LAVA_A3_TORCH_032_032_V3_M002_20260307_IND.zip` | — | 2026-03-07; config code `032_032` vs `032_024` |

Tools for DA builds: CM2 MTK / Miracle Box (Windows, commercial) are the
standard path on the repair sites — MTBoss/mediatek_flash are the
open equivalents for the BROM side.

### 1.9 SIM800/SIM800L (MT6261 modules) — **PARTIAL**

SimCom's SIM800L hardware design guide (public PDF) documents an
MT6261-based quad-band GSM/GPRS module (SIM800H/L use MT62601 variant).
Useful for modem AT-command surface and power/RF design — but the module
firmware is proprietary SimCom code, not an open L1. OsmocomBB's MT6261
wiki page itself is thin: essentially the fernly6261 pointer.

---

## 2. Variant clarification

### 2.1 MT6261DA — **PARTIAL**

CM2/repair-site listings consistently label current Torch/Vibe/A1-2025
builds "MT6261DA"; a CM2 log for another DA device (Walton MM26i) shows
`FLASH 00EF0070 0016` (Winbond W25Q32, same `EF7016` as Lava),
`FLASH_LEN 0x400000`, `INT_RAM 0xD000` (52 KB — matches this board's
SYSRAM ceiling), `EXT_RAM 0x400000`. The datasheet ordering table lists
**MT6261DA/A as the TFBGA-145 non-security version**. One seller page
claiming "ARM Cortex-A7" for MT6261DA is **false** (datasheet: ARM7EJ-S).

### 2.2 The 3 MB vs 4 MB question — **reconciled (hypothesis, strong)**

Distributed Torch `.bin` files read 3,145,728 B (3 MB) in CM2 logs while
devices have 4 MB flash. Most consistent explanation: the **distributed
BIN is the used 3 MB region** (this repo's full readback has the top
1 MB erased and FTL ending at `0x300000`), not an MT6261M 3 MB part.
The `032_024`/`032_032` build-code change in 2026 may mark a config
revision — per-unit JEDEC + build string remains the rule.

### 2.3 Name collisions — **FOUND (new confusion source)**

"Lava A3 LTE", "Lava A3 Mini", and Android "Lava A3" (MT6750, 5.5″ 720p)
are **different phones**. Manual aggregators mix their specs into the
feature-phone A3 entry (e.g. Manua.ls lists a 5.5″/3 GB Android spec
block next to the correct feature-phone manual). The genuine A3 manual
(4 pp., diagram: torch/camera/speaker/ear-jack, SAR <1.6 W/kg) is
confirmed via Manua.ls page images. A3 Torch model no. **LF3003**
(Flipkart), A3 Power **LF3000** appear in code-listing sites.

---

## 3. Corrections to earlier reports

1. **USB version:** 1.1 FS/LS (datasheet), not 2.0.
2. **DZ09 AFE vs stock Lava AFE:** `AUDIO_RESEARCH.md` found *no* AUDIODL
   writes in stock Lava firmware. DZ09's custom `afe.c` *does* program
   `ABBA_AUDIODL_CON*` (`0xA0720000+0x80..`) extensively. Both can be true:
   DZ09 implements the route directly (author-derived from MAUI AFE code
   of other MT6261 projects), while stock Lava routes via sec-main DSP
   paths. DZ09's sequences are a candidate route-up implementation to
   test against the pending `audafe` HW probe — not proof of stock behavior.
3. **Signing:** `mtk_sign` shows the trailer is plain SHA-1 + length +
   `END\0`. For security-fused parts a verifier may still check an RSA
   signature elsewhere (GFH `sig` fields); for this repo's unsigned slot
   it's moot. The earlier "MTK signing key unrecoverable" stands for
   signed BL1/EXT, but **cloning BL1/EXT for DZ09-style chains only needs
   the SHA-1 trailer** — worth a careful offline check, not a flash repeater.
4. **MTKClient:** actually supports MT6261 (payload + config, §1.7) —
   upgrade from "verify" to "available option".
5. **Video:** software codecs (datasheet), not HW decode acceleration.
6. **"MT6261M 3 MB" theory for Torch dumps:** superseded by §2.2.

---

## 4. Gated items (exist, not freely accessible)

| Item | Where | Why it matters |
|---|---|---|
| **ZB1803 schematics** ("Lava ZB1803 Schematics Full.zip", 188 KB, 2025-09-05) and "Lava A3 Schematics Full.zip" (309 KB) | HalabTech support (member download) | Would settle camera pullups, vibrator population, panel strap, flash part |
| Lava A3 / A3 Power service manual + schematics | device-forum.com resources (membership) | Same as above |
| Lava A3 schematics page | dzkj16888.com | Alternate host, unclear access |
| Lava A3 Power boardview/bitmap | W2R Solutions app | Board-level tracing |
| GC6133 datasheet V1.01 / module guide V1.02 | 16rd.com downloads (login) | GC6133 register map |
| Full MT6261D datasheet (register-level, beyond the 85 pp. brief) | Scribd/16rd mirrors (gated) | FSPI/BTIF register maps — DZ09 headers partially substitute |
| A3 firmware ZIPs | firmwarefile/firmwarexbd/gsmxblog/HalabTech | Some free mirrors exist; several are paid/passworded — and per §8.2 of the main report, treat scatter-file instructions on these sites as unreliable |

---

## 5. Status table — every local open gap vs the internet

| Local gap (source doc) | Internet status |
|---|---|
| NOR erase/program + erase wrapper (`SD_RESEARCH §8.5`, `hal/nor.c` −1) | **FOUND ×2**: MTBoss host BROM-SFI algorithm (§1.1) + DZ09 `sf.c` `__ramfunc` driver (§1.2). EF7016 config entry still to derive |
| AFE route-up stable state, `audafe` (`AUDIO_RESEARCH §5.3/§8`) | **PARTIAL**: DZ09 `afe.c` full AUDIODL sequences (§3.2). HW verdict still needed (`audafe 1`) |
| DSP DPRAM mailbox/protocol (`AUDIO_RESEARCH §5.2`) | **FOUND**: DZ09 `dpram.h` complete register map (§1.2) |
| Camera sensor ID + init (`cam10`, GC6133/GC6153) | **PARTIAL**: GC6153 full table + ID `0xF1=0x53` public (§1.5); GC6133 datasheet gated. Which sensor is fitted remains HW-only |
| FM FSPI register map + power sequence (`fmprobe`) | **PARTIAL**: datasheet confirms 65–108 MHz/RDS/stereo demod; no public FSPI reg map or driver found (DZ09/fernly have none). ALICE_2 transcription remains the path |
| BT patch/HCI host stack (`btpatch`, LID79) | **PARTIAL**: datasheet confirms ROM-stack+patch architecture (§1.4). No public BTIF/HCI driver for 6261; Linux btmtkuart targets modern MTK UART BT, not this BTIF. HW verdict pending |
| SD DMA channel/CON (`sddma match=1`) | **PARTIAL**: datasheet confirms 16 DMA channels; DZ09 `msdc.h` headers available as cross-check. Still needs HW sweep |
| GSM L1/L2/L3 transcription, SIM ATR (`RESEARCH §8`) | **STILL MISSING**: no open MT6261 L1 found; OsmocomBB page is a fernly pointer; SIM800 firmware proprietary. PlutoMMI leaked source covers MMI/UI layer only |
| Island-B residual blob (`0xB1B20`, 34,611 B) | **STILL MISSING**: no analogous public artifact; local-only puzzle |
| Panel fitted to this unit; `MP33_004` in FTL; vibrator on other variants | **HW-only** — internet cannot answer; schematics (§4) would help for variants |
| ZB1803 schematics / boardview | **GATED** (§4) |
| A3-specific engineering codes | **STILL MISSING** beyond generic MAUI list + DZ09 `*#66*#` factory anecdote |
| Variant deltas (Torch/Vibe/King/Power, DA vs D) | **PARTIAL**: build catalog + DA ordering info (§§1.8, 2.1–2.2); per-variant HW deltas undocumented |
| Full register-level datasheet | **GATED**; 85 pp. brief + DZ09 headers substitute (§4) |

---

## 6. Recommended next steps (in order)

1. **Vendor the references**: clone DZ09 + MT6261_OS into `refs/`
   (gitignored, like fernly) and MTBoss beside `mediatek_flash/`.
2. **Port DZ09 `sf.c`/`sfi.c`** into `hal/nor.c` as `__ramfunc`, adding an
   `EF7016` DFCONFIG derived from stock init — SRAM-probe JEDEC→erase→
   program→verify in the settings pool first (per `SD_RESEARCH §8.5`).
   Keep MTBoss as the host-side fallback/recovery path.
3. **Use `dpram.h` + DZ09 `afe.c`** to define the `audio_pcm` route-up
   state; test with the `audafe 1` HW probe before believing either.
4. **Camera**: try the LuatOS GC6153 ID read (`0xF1`) in `cam10` alongside
   the existing criteria; diff its init table against stock ALICE_2.
5. **MTKClient** as a second BROM reader to cross-check `mediatek_flash`
   dumps (and its LEgacy DA mode for DA-labelled Torch builds).
6. **Schematics**: obtain HalabTech ZB1803 package through legitimate
   channels if camera/pullup/vibrator questions must be closed statically.

## 7. What the internet does *not* have (accept and move on)

No public MT6261 L1/DSP firmware, no FSPI FM register map, no BTIF host
stack, no Island-B-residual analog, and no A3-verified dial-code list.
These remain reverse-engineering tasks against `dump.bin` + HW probes,
exactly as `RESEARCH.md` §15 scoped them.

## 8. Sources (fetched/inspected 2026-12-13)

- MTBoss README + `research/FLASHING_ALGORITHM.md` + `main.go` — <https://code.luxferre.top/luxferre/mtboss>
- MediatekInfo/DZ09 source tree (cloned) — <https://github.com/MediatekInfo/DZ09>; fork RuslanZS/MT6261_OS — <https://github.com/RuslanZS/MT6261_OS>
- MediatekInfo/mtk_sign (`Src/mtk_sign.lpr`, `SHA1.pas`) — <https://github.com/MediatekInfo/mtk_sign>
- MT6261D GSM GPRS SOC Processor Technical Brief v1.01 (2014-10-21, 85 pp., public mirror) — specs cited in §1.4/§2.1
- urjaman/fernly@fernly6261 README — <https://github.com/urjaman/fernly>; sodnpoo vibration-motor dump writeup — <https://sodnpoo.com/posts.xml/mediatek_mt6261_rom_dumping_via_the_vibration_motor.xml>; gbryant/sylvania-mt6261 — <https://github.com/gbryant/sylvania-mt6261>
- bkerler/mtkclient MT6261 brom_config + payload — <https://github.com/bkerler/mtkclient>
- LuatOS disp(camera) GC6153 table — <https://luatdoc.papapoi.com/wiki/pages/588.html>
- OsmocomBB MT6261/SIM800 pages — <https://osmocom.org/projects/baseband/wiki/MT6261>; SIM800L(MT6261) HW design (SimCom public PDF) — <https://simcom.ee/documents/SIM800L/>
- Firmware catalogs: gsmxblog Lava A3 Torch/Vibe (MT6261DA), firmwarexbd ZB1803 build log, halabtech ZB1803/A3 schematics listings (2025-09-05), device-forum A3/A3-Power resources
- Manua.ls Lava A3 manual (4 pp.) — <https://manua.ls/lava/a3/manual>
- wangzhibinjunhua/plutommi (leaked MAUI MMI source) — <https://github.com/wangzhibinjunhua/plutommi>
