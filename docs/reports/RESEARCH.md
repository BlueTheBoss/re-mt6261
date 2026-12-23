# Lava A3 (MT6261) — Consolidated Stock-Firmware Research

**Date:** 2026-12-13 · **Scope:** full reverse-engineering campaign over `dump.bin` (stock 4 MB
SPI-NOR) + `brom.bin` (64 KB BootROM), the decompression of every embedded image, function-level
inventories of BROM/bootloaders/primary-MAUI, GSM/BT transcription mapping, asset/string
regeneration, and the hardware-probe plan for remaining runtime unknowns.

> **Current-state correction (2026-12-23):** This report preserves dated
> reverse-engineering and bring-up snapshots. For current behavior, use the
> repository [README](../../README.md), [roadmap](../ROADMAP.md), and
> [hardware probes](../HW_PROBES.md). SD CMD24 writes are implemented and the
> owner confirms ordinary file writes work; Files supports directory browsing,
> rename, and safe empty-folder deletion. NOR erase/program and A/B settings
> are hardware-proven at `0x1FC000–0x200000`. Do not repeat destructive SD
> probes or format the owner's non-spare card. Older statements below that say
> SD writes are pending, Files is read-only, or NOR writes are disabled describe
> earlier snapshots, not the current tree.

This file consolidates `docs/STOCK_RE.md` (waves 1–19, Dec 2026-12-06…09), `docs/HARDWARE_NOTES.md` §10,
`docs/HARDWARE_NOTES.md`, and the 2026-12-13 eight-track regeneration campaign
(`TRACKING.md` index in `/tmp/opencode/re_work/`). Where this file and older docs disagree,
the **corrections in §14 win**.

> ⚠️ **Artifact location warning:** decoded binaries, CSVs and corpora produced by the campaign
> live under `/tmp/opencode/re_work/` (ephemeral). Every artifact below lists its SHA-256 so a
> regenerated copy can be verified, plus the script/method to regenerate it (§16–17).

---

## 0. Sources, hashes, toolchain

| File | Size | SHA-256 |
|---|---|---|
| `dump.bin` | 4,194,304 B | `104b56708d6a5706304b5d0ec796b6853650c877a052a9568287847d1e589c7e` |
| `brom.bin` | 65,536 B | `7409a962a9e331aa8b5bd4e1d87a2d88cc0f2d0195c7a72f1165d4d1936b8d61` |

Device: Lava A3, board `ZB1803_INDIA_PCB01_GSM_MT6261_S00`, stock build
`LAVA_A3_032_024_V3.0_M017_20191107_ENG_IN.BIN` (`LAVA61M_2432_11C_HW`, 2019/11/07).
SoC MediaTek MT6261 (ARM7EJ-S, `HW=6261:8000`, `SW=CB01:0001`, BROM `0x05`, ~260 MHz stock MPLL).
Flash: Winbond `0xef7016` 4 MB SPI-NOR. Panels: ST7735S **and** GC9106 (both compiled in, strap-selected).

Toolchain used: python3 (stdlib `lzma`), Capstone 5.0.7/5.0.9, Unicorn 2.1.4,
`arm-none-eabi-objdump` 2.47, fetched `donnm/mtk_fw_tools/unalice.py`
(sha256 `f0668b2daf0293292e2c44681fbef7f04cf095ab40af7b8900221c5ece69a0d9`).
No Ghidra in this environment; decompilation notes are Capstone-based register-level pseudocode.

Method shorthand (from STOCK_RE): **V** = verified in disassembly, **S** = strong
string/literal evidence, **H** = hardware-probed, **U** = unknown.

---

## 1. Flash & memory map (V)

SPI-NOR XIP at `0x10000000`. Full table in `docs/HARDWARE_NOTES.md` §10; essentials:

| Flash offset | XIP VA | Contents |
|---|---|---|
| `0x000000–0x000800` | `0x10000000` | `SF_BOOT` serial-flash header |
| `0x000800–0x002800` | `0x10000800` | `BL1` (GFH `sig=1`, loads SRAM `0x70006000`) |
| `0x002800–0x00A000` | `0x10002800` | `EXT_BOOTLOADER` (GFH `sig=1`, XIP) |
| `0x00A000–0x00A5B0` | `0x1000A000` | Main MAUI GFH header (`sig=0`, **unsigned**, `load=0x1000A000`, `jump_off=0x5B0`) |
| `0x00A5B0–0x0C2FDC` | `0x1000A5B0` | **Primary MAUI ROM** (756,268 B) |
| `0x0C33DC–0x2B478C` | `0x100C33DC` | Secondary ALICE image (nested GFH): sec-main chunk + DCMGBODY + ALICE_2 |
| `0x2B4800–0x2B5000` | `0x102B4800` | `LAVAMOD2` vendor data/jump stub |
| `0x2B5000–0x300000` | `0x102B5000` | FTL/FAT12/NVRAM (`NVD_IMEI @0x2BDC40`, `CALIBRAT @0x2BDC60`, backup `0x2FE000`) |
| `0x300000–0x400000` | `0x10300000` | Erased tail (`0xFF`, 1 MB) |

Address spaces: PSRAM window `0x00000000` (4 MB, **only when `EMI_REMAP=3`** — stock runs mode 3;
BROM leaves mode 0), SYSRAM `0x70000000–0x7000B000` (52 KB on-chip, usable ceiling `0x7000B000`),
XIP flash `0x10000000–0x103FFFFF`, peripherals `0xA0000000–0xA0FFFFFF`,
modem/DSP `0x82000000–0x82CFFFFF` (DP RAM `0x82200000`, AFE `0x82CD0000`),
modem peripherals `0x83000000–0x830FFFFF`, BootROM `0xFFF00000` mirrored every 64 KB.

**Safe custom slot:** `0x00A000–0x2B5000` only. Bootloaders and NVRAM/calibration are never overwritten.

---

## 2. Boot chain — BROM, BL1, EXT_BOOTLOADER (V, function-level 2026-12-13)

Deliverables: `/tmp/opencode/re_work/brom_boot/` — `functions.csv` (1,238 functions:
BROM 686 / EXT 424 / BL1 128; sha256 `39778f17dfa2dbe8656b9820dc78a8902f7ee731449d14a81b027c7b7f8ddf4c`),
`NOTES.md` (557 lines register-level pseudocode), `INVENTORY.md`
(sha256 `9167208dc75ef4fb57334b61123ef4345a74c23c9287c23817e190d625b01982`), 1,084 disasm files.
Coverage: BROM 43.57% (28,552/65,536 B), BL1 65.56%, EXT 65.55% — gaps are literal pools,
padding/descriptor data, and 91 unresolved register-indirect sites (`blx r7`, SRAM veneers).

Key findings:

- **BROM vectors** @`0xFFF00000`: reset→`0x3C`; boundary word pair `0x70000000…0x7000B000` @+0x20
  (the SYSRAM ceiling everything relies on); second boundary table @`0x81EC`; reset stub sets
  `sp=0x70003F58` via `0xFFF0812C`.
- **GFH headers:** BL1 `sig=1`, load `0x70006000`, jump `0x140`; EXT `sig=1`, load/jump
  `0x10002800/0x60`; MAUI `sig=0`, load `0x1000A000`, jump `0x5B0`.
- **SHA-1 trailers** (`MTK_FEND@0x2694/0x9CE4`) recompute-match over `[start,FEND]` — the signed
  images are internally consistent; the MTK signing key itself is **not in the dump** (§15).
- **USBDL entry:** mode-detect (`0x00AA6`) → wait-configured (`0x01B7A`, `0E8D:0003` descriptor
  fields @`0xFFF07D98/AC`) → 4-byte sync `A0 0A 50 05` (device replies `~b`/`b+1`) → dispatcher
  `0x061F6`. `simple_da` (`mediatek_flash/payload`) is **host-commanded** (`CMD_JUMP_DA=0xD5`,
  jump address from USB, no BROM literal).
- **EXT GFH validation (the custom-slot enabler):** call chain `02E28→030D8→03412→0339C/03990`;
  `03412(0x100)` hardcodes MAUI header `0x1000A000` (via `03C98`); `0339C` checks
  magic/tag/bounds + `sig/sig_len/jump`. **There is no hash verification in EXT** — the unsigned
  path requires exactly `sig=0, sig_len=0`, which is what `firmware/boot/mk_gfh.py` writes.
- **EXT→MAUI jump:** driver `0x08B08`: `entry = hdr + [hdr+0x30]` (via `08AF0`), conditional
  `EMI_REMAP=3` @`8B3E`, `blx` through `0x099FC` (`bx r0`); plus main-fallthrough veneer
  `05400→0x70005021`.
- **Scatter-load (ARM, matches STOCK_RE §13.1):** BL1 scatter `0x7000769C/D0` via memmove `77C0` /
  memset0 `77F4`; EXT `0x10007548` copies the 0x5C-byte template `0x10009A00→0x70005F18`,
  `0x10007490` segment table via SRAM veneers `53F0/53F8`.

---

## 3. Primary MAUI image — structure and function inventory

VA `0x1000A5B0–0x100C2FDC`, 756,268 B (`0xB8A2C`), carve = flash `0xA5B0`, GFH
`load=0x1000A000, jump=0x5B0, file_len=0xB8FDC` (byte-verified).

### 3.1 Layout facts (V)

- Vector table: 8× ARM `ldr pc,[pc,#0x18]`; literals
  `0x1000A670, 0x22C, 0x24C, 0x288, 0x2A8, 0, 0x700087A0, 0x12E4` (only reset is in-image).
- **Task-config table** @`0x10064430` (header @`0x10064418` = `{1, 108, …, 0x44}`), 108×24 B records
  `{name_ptr, queue_ptr, queue_depth, stack_size, entry_ptr, flags}`. **`entry==0xF0F0F0F0` = not
  created (67); 41 created.** Independently re-parsed 2026-12-13 — GSM alignment in STOCK_RE §12.3
  confirmed correct. **Only 3 of the 41 created tasks have primary-image entries**
  (TST `0x1000FBCD`, IDLR `0x1000F969`, GDC `0x1000F95D`); the rest are ALICE_2 stubs, sec-main
  RAM, or SRAM. Created set includes `NVRAM, TST, TR, IDLR, RATCM, RSVA, MM, CC, CISS, SMS, SIM,
  SIM_2, L4, RR, CAL, CAL_LOW, L1, L1_2, FMR, DRVKBD, DRVBMT, AUX, USB, BRT, AUDIO,
  L1AUDIO_SPH_SRV, VFILE, V2DEC, VSRC, FT, FTC, FMT, GDI, MMI, GDC, GDD, UDX, MED, VIDEO, IDLE, BT`.
  **Not created:** `LLC, SNDCP, SM, DATA, RATDM, EXT_MODEM, ABM, MBBMSDRV/2, MMS, NMS, SNS, TCPIP,
  SOC, WAP, PPP, …` — the GPRS data plane is configured but **not instantiated** in this build.
- Module/task name tables @flash `0xBA963–0xBAE77` (index = module ID) — presence proves the ID
  exists in the MAUI build config, **not** that the task is created (see above).
- Known-data islands inside primary: Island A LZMA chunks `0x67074–0x7C507`, Island B
  `0x84BC4–0xB0F08` (60 chunks, §4.4), task table, GPIO board struct `0x10083C14`, FM init table
  (31×6 B @`0x1008467A`), BT script/USB descriptor records `0x10066F40–0x10067074`, font tables,
  NVRAM LID defaults `0x100C13B0–0x100C2100`, DPRAM bank table (14 pairs @`0x100BAF14`:
  `(0x82200000,0x800)` sub-bank first, then `0x82200000…0x82260000` step `0x10000` size `0x8000`,
  then `0x82100000…0x82150000`).

### 3.2 Function inventory — Run 1 (recursive sweep) and Gap-close Run 2

Run 1 (seeded recursive traversal: vectors → task entries → STOCK_RE manual list → BL/BLX →
pool/word pointers) found **1,411 functions** (1,263 Thumb / 148 ARM), 84,072 code bytes
(**11.12% — a lower bound**), 43.50% unknown residual. Honest limitation: exported clusters
called only from ROM2 (no primary BL caller) stayed unseeded; a linear gap-sweep prototype
timed out at 900 s on backward-B loops.

**Gap-close (2026-12-13, `sweep_gap.py`)** fixed the sweep and added two seed sources:

1. **External ROM2 callers:** ROM2 never Thumb-BLs into primary (0 direct targets — calls go via
   veneers/literals), but ALICE_2 ARM-BL hits **179 new** primary functions and sec-main carries
   **834 distinct literal pointers** into primary. → phase2c added 399 seeds.
2. **Prologue scan:** boundary-filtered `push{…,lr}` (Thumb) / `stmfd sp!,{…,lr}` (ARM) over
   unknown bytes → 712 candidates, **550 added**.
3. **Fixed linear sweep:** per-run `run_seen` loop detection, backward-B abandon, per-mode time
   budget (180 s Thumb / 120 s ARM), per-range accept cap → 576 Thumb + 110 ARM seeded.
4. Manual GDI seeds `0x1001ABDC` / `0x1001C4F8` (now present in CSV: 24 B / 122 B, high conf).

**Result (deterministic — two runs byte-identical):**

| Metric | Run 1 | Gap-close |
|---|---|---|
| Functions | 1,411 | **3,637** (3,259 Thumb / 378 ARM) |
| Code bytes | 84,072 (11.12%) | **201,782 (26.68%)** |
| Literal pool | 8,242 (1.09%) | 17,090 (2.26%) |
| Known data | 316,452 (41.84%) | 316,414 (41.84%) |
| String / zero / FF / ptrtab | 0.90 / 0.73 / 0.03 / 0.83% | 0.85 / 0.69 / 0.03 / 0.66% |
| **Unknown residual** | **328,959 (43.50%)** | **204,172 (27.00%)** |

Seed-source counts (best-per-function): `bl` 1,807 · `linear_gap` 659 · `prologue_scan` 420 ·
`phase2_word_ptr` 321 · `external_rom2` 311 · `manual_known` 61 · `phase2_pool_ptr` 28 ·
`bl_scan` 18 · `vector_table` 9 · `task_primary` 3. Caller-zero functions: 1,793 (mostly
ROM2-called exports — expected). Confidence: high 3,278 / medium 356 / low 3 (script-internal
heuristic; prologue/linear seeds inside data blobs — notably the BT patch payload region
`0x1007C9xx–0x10083xxx` — can still false-positive, see §15).

Largest functions (gap-close): LZMA core ARM `0x1006145C` 3,572 B · `0x10031BE8` 3,120 B
(external_rom2, newly found) · `0x1002E77C` 1,596 B (linear_gap, newly found) · `0x1001447C` 1,390 ·
ST7735S-A `0x1002D38C` 1,240 · SANGLONG `0x1002D874` 1,240 · LZMA range-dec `0x100472CC` 1,082 ·
`0x1003C360` 1,072 · GC9106 `0x1002D010` 882 · alice engine `0x1001D3C4` 766 · FTL mount
`0x10021B20` 690.

Seed corrections (Run-1 audit): `0x1000B478` is **Thumb** (30 B, `push{r4,r5,lr}` staging helper),
not ARM; `0x10019E08` is the string `"alice.c\0"`, real entry `0x10019E10` (14 B, BL@`0x1001376E`).

Remaining residual (204 KB) is now mostly *identifiable non-code*: BT patch blob
(`0x1007C9E6`, 0x7228 B per `hal/btif.h`) and its surroundings (`0x10080CD5` 5,667 B,
`0x10082300` 4,386 B, `0x1007E02C` 3,803 B…), font/data tables (`0x100BEA69` 2,963 B,
`0x100BD99C` 2,124 B), plus real code clusters still missed (`0x1004D968` 3,016 B,
`0x1006176C` 2,408 B near the LZMA core, `0x10040CD0` 1,592 B). Outputs:
`functions.csv` 3,637 rows sha256 `a53ad1e6eb6d3250f9f46cef95dfde109369dac102788ae420750e669699489b`
(Run-1 preserved as `functions_run1.csv` sha256 `163038a7…cd6334`), `gaps.csv`, `tasks.csv`,
`summary.json`, `sweep_gap.py`.

### 3.3 Transcription priorities (primary, not already reimplemented)

1. **FTL cluster:** mount `0x10021B20` (690 B), repair `0x10021E50` (254 B), normalisation
   `0x10035588` (504 B), type-writer helper `0x10038EB4` (40 B — transcribe the cluster),
   GC `0x100259DA` (190 B).
2. **SD data phase:** MSDC cmd construction `0x10011D20` (398 B — prime CMD17 suspect),
   DMA start `0x10039DA4` (702 B) + GDMA arming (stock `DMAEN` bit17 @`0x1000EC0E`),
   MSDC init `0x1001063C`.
3. **LCD ROI DMA sequence** `0x1001CA60` (helper; full sequencing in callees). Panel inits done.
4. **GDI flip/layer:** `0x1001ABDC` (24 B stub-like — real body likely via callee), `0x1001C4F8`
   (122 B). Single-vs-double framebuffer still unresolved upstream (§13.3).
5. **USB MUSB ISR** `0x1002A740` (286 B; stock = IRQ+DMA composite CDC+MSC vs our polled CDC),
   descriptor getters `0x10013CD8/CE0/CE8` + records `0x10066FA8`.
6. **BTIF init/TX drain** `0x10028700`/`0x10030054` (only ring/DMA registration missing;
   patch download lives in ALICE_2).
7. ALICE wrappers/builders/engine (`0x10019DC4`, `0x10019DD8`, `0x1001B3D8/B44C`, `0x1001D3C4`),
   LZMA core `0x1006145C` + range decoder `0x100472CC` (only if replicating the decoder),
   chunk dispatcher `0x1000F0A4`, scheduler dispatch `0x100429F0` (ARM, shape already mirrored),
   EINT register `0x10020794` (470 B).
8. Audio DPRAM helpers (`0x10044EC4/F0C`) — low value; real PCM path is ALICE_2/sec-main.

Deliberately not prioritised: LCD panel init streams, keypad read/lookup (map extracted),
PMU/RTC latch, CIRQ/GPT helpers — all already mirrored in `firmware/`.

---

## 4. Secondary ALICE image — decompression (all byte-verified 2026-12-13)

Nested GFH @`0x100C33DC`, `file_len=0x1F13B0`, descriptor @`0xC3414`
`{self=0x100C33DC, chunk1=0x100C3428, 0, DCMGBODY=0x1016CC20, ALICE_2=0x1017F5E0}`.
Outputs under `/tmp/opencode/re_work/alice2_islands/` (190 files, `MANIFEST.md`) and
`/tmp/opencode/re_work/secmain_regen/` (`REPORT.md`).

### 4.1 Sec-main (chunk 1) — byte-exact via MTK-decoder emulation

- Header @`0xC3428`: u32s `[1, 3, 0x18, 0xA97DE, 0, 0x166FDC]`; LZMA1 header @`0xC3440`
  (`5C 00 00 40 00 DC6F1600 …`, lc2/lp0/pb2, dict 4 MiB); payload `dump.bin[0xC344D:0x16CC1E]`
  = 694,225 B ending exactly at DCMGBODY. Dest VA `0xF02684CC`, unpacked **1,470,428 B**.
- **Preset dictionary resolved:** it is the ALICE_2 HW-decompressed output @ VA `0x1024C800`
  (0x17F8E0-byte scratch segment), *not* RAM history @`0xF00E8BEC` (that segment is never read
  for dict bytes — segment-select inversion, §13.1). The §14.1 HW-capture path is superseded.
- **What works:** Unicorn-emulating MTK's own decoder (`0x10046BF0`, args reconstructed from
  dispatcher `0x1000F0A4`→wrapper `0x100297F0`; only alloc/free hooked) **plus** the wrapper's
  post-decode in-place BL/BLX retranslation `0x1002F688(dest,size)`, which changes **129,392 B**.
  Final: `secmain.bin` **sha256 `9d303042c11cd2ff4d00af1d01f5b04fe1df54f6bfe3c890d856dbfba1546a32`**
  (pre-patch copy preserved as `secmain_mtk_prepatch.bin`).
- **What doesn't:** stock liblzma raw decode with the correct dict **fails DATA_ERROR at 75 B**
  (zero-dict control fails at exactly 361 B, matching §8 — harness validated). Untranslated
  ALICE_2 dict aborts the MTK decode. Inventory spot-checks pass: GIF89a @dest-rel `0x10ED90`,
  JPEG @`0x111E2C`, WAV PCM @`0x129E30`, 11,651-line string corpus generated.
- Contents: OS/media/MMI-services code (~1 MiB: `apm_comp`, MP3/AAC/AMR/WAV parsers, PCM
  route/sink, video, BT SCO, font engine, WGUI), resources (charset tables, wallpaper GIF,
  JPEG, WAV tone), Indic shaping tables (`0x12E000–0x15FFFF`, ~200 KiB), tail pointer/T9/charset
  tables + engineer AT list. **No MSG_ID strings, no L1/L2/L3 FSM code identified** — GSM protocol
  mass is in primary + ALICE_2.

### 4.2 ALICE_2 (chunk 3)

`donnm/mtk_fw_tools/unalice.py` format; header @`0x17F5E0` verified: base `0x1017F608`,
mapping `0x102A5020` (12,275×u32), dict `0x102B0FEC` (7,178×u16), regs `[4,6,7,8,9,11,12]`,
blocksize 64; stream ends exactly at `0x2B4800` (LAVAMOD2). Outputs:

- `alice2_decomp_translated.bin` — **1,571,040 B, sha256
  `f236ca9051d8926e1c742ed9d74354c69e48767b1cd3cd7690ce6b408b404fcf`** (91,816 BL + 26,544 BLX;
  VA = dec_off + `0x1024C800`). This file doubles as the sec-main preset dict.
- Raw `-t` stream 1,571,040 B sha256 `168d08495f38d76f7499883ef2b059ea56ccdd5fb10c032e692a2b5678735a6b`.
- (Doc erratum: §8 prose "1,571,070 B" → correct is 1,571,040 B, sha-validated.)

Contents: OS/KAL services, telephony-adjacent timers/tasks, phonebook (`mmi_phonebook_*`), SMS,
audio/video players+recorders+parsers (AAC/AMR/DAF/WAV), GDI GIF, file manager, **BT A2DP**,
engineer-mode comms (`+ECHIP:MT6261M`, `+EMFM:`), Gameloft framework. No UI menu
vocabulary/fonts in ALICE_2.

### 4.3 DCMGBODY (chunk 2) — 5/5 decoded (FORMAT_ALONE, consumed==packed asserted)

ROMINFO @`0x16CCA8`, 20 B entries `{flags,dest,unpacked,packed,src_off}`:

| Chunk | Dest | Unpacked | Packed | SHA-256 (prefix) | Content hint |
|---|---|---|---|---|---|
| A | `0xF03F8B40` | 9,108 | 6,321 | `897f85b0cb1a4627…` | header/table |
| B | `0xF03E12C0` | 29,504 | 16,042 | `8eb4f758549e3ea8…` | binary |
| C | `0xF01761A0` | 15,384 | 9,987 | `7fda8c2c8c1c159a…` | IRQ/task code (`NULL handler`/`CTIRQ1`, MSDC/KBD/ACCDET names) |
| D | `0xF03E89A0` | 64,008 | 30,764 | `5ff1639af4ed92e5…` | `MTK_ENCODER_V2/V3` |
| E | `0xF03E12C0` | 21,644 | 12,783 | `21dab71feb36a49e…` | iMelody (`BEGIN:IMELODY`) |

Full hashes in `alice2_islands/MANIFEST.md`. Loader chain: `alice.c @0x10019E08` →
wrappers `0x10019DC4/DD8` → builders `0x1001B3D8/B44C` (modes `0x64–0x67`) → engine
`0x1001D314/0x1001D3C4`.

### 4.4 Islands A/B

- **Island A** (primary `0x67074–0x7C507`): 15 chunks **decoded + expanded** — 13 raw LZMA1
  (synthesised props `0x5C`/dict 4 MiB header from pool @`0x45478`, 24 B trailers
  `{A,0,unp,self,start,packed}`) + 2 stored (C02/C03, 12 B trailers). Expansion verified in
  disasm (caller `0x1005B8A0`; sel1→type-4 `0x10044E84`, sel2→type-3 `0x10044F0C`,
  C09→type-6 `0x10044EC4`): type-4 = C01–C08 (BE24→LE32 @`0x82040000+(A<<2)`),
  type-6 = C09, type-3 = C10–C15 (@`0x82130000/0x82260000+(A<<1)`). Contents: font/resource
  tables (smooth ±32767 curves). Plain table follows @`0x7C508`.
- **Island B** (primary `0x84BC4–0xB0F08`): **60/60 LZMA1 chunks decoded** (props `0x5C`, dict
  4 MiB; chunks 1–43 carry a 4 B BE prefix `{unp_u16BE,packed_u16BE}` verified == header/consumed;
  44–60 none, 4-aligned headers). GIF89a in chunks **1, 9, 41, 42** (exact, §3); chunks 44–50 are
  3,958 B glyph tables, **chunk 51 is 1,426 B** (doc correction), 52–60 UTF-16LE language packs.
  No 20 B chunk-table/VA pointers to these headers exist in primary/ALICE_2 (searched);
  sequential walk is byte-exact.
- **Unexplained residual** `0xB1B20–0xBA253` (34,611 B, sha256
  `61abbf4a8910ee803423a45d087a6340b21a25714ac1b2cd9fb89f2e0788cbe0`, entropy 7.994, saved raw):
  liblzma FORMAT_ALONE/RAW (props `0x5C/0x5D`) → `Corrupt input data`; FORMAT_XZ →
  `Input format not supported`; no plausible LZMA header anywhere in the residual. Not a 61st
  standard chunk — preset-dict/other encoding or non-LZMA blob. **Open.**

---

## 5. OS architecture (Nucleus PLUS / KAL) (V)

MAUI is **Nucleus PLUS 1.11.19** with KAL-style layering: tasks + per-module queues (`<NAME> Q`),
HISRs (`VISUHISR, DRVHISR, GFXHISR, L1_HISR, TIMER_HISR, L1Audio_HISR`), event scheduler
(`Evshed Pool`), pools (`SYSPOOL, INTSRAM, INTVECT`), named mutexes. Stage-2 init:
Thumb `0x1000B414` (14 stub calls) → scheduler dispatch `blx 0x100429F0` (ARM context switch
`LDM SP!,{r4-r12,PC}^`) — **not** a superloop. Per-module base timers live in ALICE_2
(`CAL/BT/FMR/GDD/cc/CISS/L4C/MM/RAC/SIM/SMS/RRM_TIMER`, …) + primary `BMT Timer`; creation via
`kal_create_timer @0x10033B68`. **ILM layout (confirmed in bodies):**
`{+0 u16 src, +2 u16 dest-mod, +4 u16 ?, +6 u16 msg_id, +8 ptr local-para, +12 ptr peer-para}`.
Shared KAL recv-loop idiom: recv → tag dest-mod → `dispatcher(ilm)` → free unless
`ilm+0 == 0x67` ownership sentinel. Deep FSM clusters dispatch via a byte-table switch helper
in SRAM (`0x70008BAC`, never-returning BLX + inline tables).

---

## 6. Peripherals & board (V/H — details in `docs/HARDWARE_NOTES.md`, `docs/STOCK_RE.md` §4–6)

- **Pinmux:** stock board table @`0x10083C14` (MODE words @`0x10083C3C`) fully decoded —
  keypad KCOL/KROW pins, SD pins 31–36 mode-1, GPIO47 pull-down strap (panel select),
  camera SCCB pairs, SIM1 GPIO37–39 / SIM2 GPIO40–42 (dual SIM).
- **MMIO literal-pool census (primary):** PMU `0xA0700000` 84, RTC `0xA0710000` 82,
  LCD `0xA0450000` 73, GPIO `0xA0020000` 68, CONFIG `0xA0010000` 62, USB `0xA0900000` 43+14 PHY,
  CIRQ 31, WDT 30, ADIE_CIRQ 24…
- **LCD:** SIF @`0xA0450F80/0F90`; ST7735S + GC9106 init streams both in primary
  (`0x1002D38C`/`0x1002D010`, SANGLONG variant `0x1002D874`); backlight = PMU ISINK0/1/2
  (`0xC00/0xC10/0xC20`), LCD channel is ISINK0. Custom-FW fixes (from `docs/HARDWARE_NOTES.md`):
  `GPIO_DIN` offset `0x0400`, no blocking `LCD_STA&1` stall, `CLK_CONDH[6:4]=5` (26 MHz XTAL SIF
  when MPLL off), GPIO45 mode-1 reset.
- **Power/clocks:** RTC `BBPU/WRTGR` battery latch with the full stock tail (ungate 26 MHz,
  `BBPU|=0x430C` + commit, clear `RTC_PDN1[3:1]`, `POWERKEY1/2 = 0xA357/0x67D2`, `STRUP_CON2`
  flag `0x010D`, `PMIC_CTRL9` WDT timeout `0x37`) — missing tail = dies on PWRKEY release.
  MPLL overclock validated (`o4` = multiplier 8, live `o0–o4` switching in custom FW).
- **USB:** stock = composite CDC+MSC, runtime-built descriptors (PID candidate `0x0001`),
  MUSB DMA, IRQ-driven. Custom FW ships CDC-only PID `0x0003` (polled) — verified working.
- **SD/MSDC0** @`0xA0130000`: stock uses DMA (`DMAEN` bit17 @`0x1000EC0E`, GDMA ctx
  `0xF0057CA4` family). Custom FW current state (`hal/sd.c`, 633 lines): **PIO is the
  production path, HW-verified** — stock pinmux GPIO31–36 (fixed from wrong camera pins),
  VMC LDO, CMD0/8/ACMD41/2/3/7 (+CMD16 SDSC), stock CMD templates (`0x10037FBC`; BLKLEN in
  SDC_CFG, not SDC_CMD — old `blk_len<<16` was the CMD17-hang bug), divider auto-trial
  (32→16→8→4→2 by 0xAA55 signature, fallback 64), GPT4 timeboxed waits everywhere.
  **DMA experiment in-tree:** `sd_read_sector_dma_ex(lba,buf,chan,ctrl)` implements the stock
  sequence (GDMA ungate, FIFO-clear-before-arm, chan reset/ack, CON ctrl, DMAEN, CMD17) with
  `sddma <lba> [chan] [ctrl]` console comparing DMA vs PIO FNV — but production reads still
  use PIO: chan-2 arming timed out CMD17 at accept on HW (suspect channel programming/layout
  vs stock ctx). DMA promotion awaits the `sddma match=1` HW verdict + transcription of MSDC
  cmd construction `0x10011D20` / DMA start `0x10039DA4`. FAT32 support is **read-only** with
  chain-walking range reads (subdir browsing, HEX/Reader; see §7).
- **Audio:** AFE base **`0x82CD0000` wins on HW** (P7; `0x82CE0000` stock refs are another/dead
  block); PMU speaker amp works in custom FW; full PCM/DAC path needs stock DSP/ABB setup.
- **FM:** internal FSPI @`0xA0260000` (no external chip); transport + 31-entry init table
  extracted (§6.2) and mirrored in `hal/fm.c`, but HW reads return 0 — power/clock prerequisites
  live in the ALICE_2 FM driver (see §11 probe plan).
- **Camera:** GC6133/GC6153 SCCB drivers + init tables in ALICE_2 (§6.2/§13.3 solved on paper);
  HW-SCCB path not yet replicated — data pins idle low with no latchable pullup (cam9 A/B identical
  garbage `0000 A8 A8` = FIFO artifact). Presence probable, ID unconfirmed. Board pulls likely required.
- **I²C:** HW controller @`0xA0120000` proven (transfer helper `0x1004903C`, divider `0x100454A0`
  field values exact); full register map still UNKNOWN. GPIO43/44 scan: 0 ACKs (no devices).
- **SPI** @`0xA01E0000`: proven unused on this board (pins 26–29 = camera mode1).
- **Sensors verdict:** analog inputs (VBAT/ISENSE/headset AUX channels) exist; **no
  accel/touch/GPS/vibrator motor populated** on this unit (VIBR LDO enables electrically, no
  vibration ×2, zero `vibrat` strings in any corpus).
- **Headset detect:** GPIO52 (`DIN1` bit20 / EINT23) drops on insertion — HW-confirmed; AUXADC
  ACCDET hunt superseded, thresholds still U.

---

## 7. Filesystem, FTL, NVRAM (V)

FTL @`0x2B5000–0x2FE000`: 73 blocks × 4 KiB (+2 backup-pool blocks), 32 B block headers (`u16 seq/generation`, type byte;
types include NOR-writer/GC stages from §7: writer `0x10038EB4`, GC `0x100259DA`). Logical FS
holds `@BT/@SMSSIMCUST/NVRAM/games/photos` (`@SMSSIMCUST` = SMS store), phonebook/SMS/profile
stores (`MP0C_003` 44,000 B; semantics UNKNOWN). NVRAM records are LID-addressed (defaults table
primary `0x100C13B0`; BT LID79=`MP33_004` §9). **Values (IMEI/RF calibration/BD_ADDR/link keys)
are device-unique secrets — structure only, redacted in all campaign outputs** (see §10.3).
Custom FW: NOR reads work (`hal/nor.c`); erase/program **disabled** (return −1) pending an
SRAM-resident SFI probe — settings persistence is RAM-only until HW-proven.

**File reader/management — current state (2026-12-13, in-tree):**

- *SD/FAT32 (`hal/sd.c` + Files UI):* mount parses MBR-or-VBR + BPB validation, then lists
  **max 12 files** (`SD_MAX_ROOT_FILES`), 8.3 or assembled LFN names (volume/deleted
  entries skipped), `size/first_clus/is_dir` captured. `sd_read_file_head()` reads **only the
  first 512 B sector of the first cluster**, and the HEX inspector and `.TXT` Reader still
  use it, so those two work on the first 512 B of a file only (Reader footer shows true file
  size; content past 512 B is unreachable there). The HAL now also has chain-walking
  streaming reads (`sd_fat_next_clus`, `sd_open_clus/path`, `sd_read_next_sector`,
  `sd_seek_sector`; FAT sector cached in PSRAM), used by the WAV player, HEX/Reader
  range reads and the Files subdirectory browser. No FAT12/16-on-SD. CMD24 writes
  exist for Delete and Save Log (HW verdict pending); no rename/mkdir/copy. Files scene: 7-row scrolling
  list with DIR/BIN tags + sizes; activate → HEX inspector; Reader scene filters root `.TXT`.
- *Internal FTL/FAT12 (`hal/nor.c`, read-only):* `nor_ftl_read_file(path,out,max,&size,&fnv,&nz)`
  — builds a logical-sector map from the 73 FTL block headers (types `39/3D/7D/BD`, newest-seq wins,
  `0xC0`-prefixed entries, 512 logical sectors max), walks the FAT12 BPB (part_lsec=1),
  root + subdirectory cluster chains with 8.3 case-insensitive paths, streams file content
  computing FNV-1a + nonzero count (privacy-safe when `out==NULL`: `btnvr`). Host-verified
  against `dump.bin`; on-device use so far is console-only (`btnvr`, `nor`) — **no Files-UI
  browsing of internal storage**, and no FTL writes/GC/repair (mount `0x10021B20` cluster
  §3.3 remains untranscribed). Stock FTL semantics (`MP0C_003` phonebook/SMS stores etc.)
  still UNKNOWN beyond structure. Host regression: `make -C firmware test-ftl` runs this
  reader against `dump.bin` (MBR-aware BPB lookup, path walk, erased-sector semantics,
  wrap-safe sequence compare).

---

## 8. GSM stack — mapped boundary + transcription backlog (T2a, 2026-12-13)

Deliverables: `/tmp/opencode/re_work/gsm_backlog/BACKLOG.md` (T-01…T-54, 6 phases),
`gsm_msgids_tables.csv` (76 rows), `LAPDM_RESOLUTION.md`.

**Created GSM tasks** (byte-verified §3.1): `L1, L1_2, RR, MM, CC, CISS, SMS, SIM, SIM_2, L4, RATCM`
(+ `RSVA`, `USB`, `FT`…). Handlers: ALICE_2 main loops (CC/CISS/MM/RATCM/SMS/SIM-dispatcher/L4)
behind 12-byte descriptor-address stubs whose pool values `0xF036xxxx` are **20-byte descriptor
structs in sec-main data** `{word0=main loop, word1=init fn, 0, 0/word3, 0}` — follow word0/word1,
never transcribe a stub as a body. Sec-main direct cluster: RR loop (dest-mod−43 → ctx-setter
`0xF0304ED4` + FSM `0xF026B600`, four msg×state tables @`S+0x11FF58/120358/120758/120DB8`,
`S=0xF02684CC`), RSVA, L1/L1_2 loops (msg thresholds `0x1363/0x3D11/0x1739`).

**Dispatch evidence (§13.7, msg-id sets):** CC `{0x343,0x342,0x33F,0x344,0x32A,0x3CFA,0x1BEB}`,
MM `0x2BF–0x2EE`, CISS `0x389–0x392`, RATCM `0x1D98–0x1DE0`, SMS `0x3EE–0x405`.
Timers (via `kal_create_timer @0x10033B68`): SIM 21/22, L4C 25, RAC 32/33, CC 15+inst, MM 13+inst,
RRM 43+ret, BT 202, FMR 75, GDD 161.

**LAPDm — RESOLVED (2026-12-13):** §13.7 (byte-level) is authoritative over §12.2's string-search
negative. Stock builders in sec-main (dest-rel offsets, arithmetic closes exactly):
generic formatter `sec+0xA43A0` (=VA `0xF030C86C`), UI sender `sec+0xEE04` (`0xF02772D0`),
SABM/DISC builder `sec+0x62304` (`0xF02CA7D0`); dispatch table @`0xF0388150` contiguous with the
RR FSM tables. The miss is explained: the code is unnamed — string search fails, wire-constant
search succeeds. `firmware/services/lapdm.c` already implements the TX wire format
(SABM/UA/DISC/UI/I/RR/RNR/REJ, T200/N200 simplified, 21 B SACCH / 23 B SDCCH padding `0x2B`).
Still open: RX air-frame parser + T200 delivery (U), and byte-settling the builder bodies
against the regenerated sec-main (now possible — not yet done).

**L1/DSP & SIM (boundary only):** no DSP binary in any plaintext corpus; ARM side programs modem
MMIO + DPRAM mailboxes (TDMA `0x1003A410`, BSI/BPI init loops, 14-entry DPRAM bank table
@`0x100BAF14`, speech handshake @`0x82207Cxx`). SIM/USIM: only the DCL stub is plaintext
(DCMG-C chunk64, 84 B structs, 47-entry `SIM_DCL` table); ATR/EF/APDU helpers are external BLs
into sec-main; **COMP128 tables + AES S-box proven absent** (A3/A8 on-card). **GPRS/TCPIP/WAP
code absent from all decoded corpora and not instantiated** (§3.1) — do not chase.

**Transcription order (T2a):** Phase 0 infra (KAL recv loop, byte-table helper `@0x70008BAC`,
ILM/timers, descriptor resolution) → Phase 1 SIM (dispatcher `0x1025A25C` → 17 sec-main bodies)
→ Phase 2 RR+LAPDm → Phase 3 MM/CISS/SMS/CC → Phase 4 RATCM/L4/GAS/RSVA → Phase 5 L1/L1_2/L1SM/DSP.
Proof ladder per body: SIM ATR → LAPDm SABM → RR cell-select → … (needs SIM + live BTS for air tests).
OsmocomBB layer23/file mapping per body is in `BACKLOG.md` (clone was absent this pass — re-clone
before implementation).

---

## 9. Bluetooth — complete map, dead-code discovery (T2b, 2026-12-13)

Deliverables: `/tmp/opencode/re_work/bt_patch/AUDIT.md` (249 lines), `btpatch.patch`
(265 lines), `HW_TEST.md`, `BUILD_CHECK.md` (patch builds clean in a copy:
layers OK, all images link, GFH payload `0x183d4`).
**Update 2026-12-13 (in-tree):** the patch was adapted and integrated by the user —
`btif_rx_pump()`+`rxtot`, per-chunk ACK wait, erased-flash guard, stock LID79 defaults
extracted from sec-main `0xF03697D0`, tick-patched `params47`, exposed `btpatch [pump|down|seq]`
+ `btnvr` (see bullets below). `fw_flash_gfh.bin` rebuilt. HW confirmation still pending.

- **Chip:** integrated MT6261 BT 3.0 core (BR/EDR only, no BLE); transport BTIF @`0xA00B0000`
  (primary: TX drain `0x10030054`, RX drain `0x1002FFB0`, init `0x10028700`). Full stack
  (A2DP, bonding, profiles, persistence, engineer mode) mapped in STOCK_RE §11 (BT-1/2/3).
- **🔴 Headline (audit-time, now superseded in-tree):** `bt_patch_download()` and
  `bt_hci_script_run()` originally had **zero callers** (dead code) — "TX proven" was FIFO
  acceptance only, no event ever read back. **Current tree:** both are called from
  `btpatch` (`main.c:1773ff`): `btpatch pump` (RX drain dump), `btpatch down` (init+patch),
  `btpatch`/`seq` (init → patch → pump → HCI_Reset `0x0C03` + framed event → 11-cmd vendor
  script → up to 8 script events). Plus `btstat/btinit/btcmd/btev/bttx/btrx` and
  `btnvr` (privacy-safe `MP33_004` len/FNV/nonzero probe via `nor_ftl_read_file`).
- Transport init matches stock register-for-register (clocks `0xA200`/`|=0x44`/`[0xA0010328]=2`,
  `R48=1`, `R4C 1→3`, stale-FIFO drain at init); omissions remain: DMA ch15/16, rings, CIRQ38,
  CTRL left 0/RXIE off (stock ends RXIE=1, interrupt-driven). Audit gaps G1–G6 status:
  cumulative `rxtot` counter ✅, drain-between-commands via `btif_rx_pump()` ✅,
  `hci_recv_event` desync hardening (hdr≠0x04 bail + drain) ✅; CTRL/IRQ + INTSTAT + DMA still open.
- **Patch framing verified byte-by-byte** (audit vs dump): payload @XIP `0x1007C9E6`, 0x7228 B
  = 29,224 B = **122 chunks** (121×240 + 184), types 0/1/2, first chunk's first 4 data bytes
  zeroed. **In-tree now:** per-chunk HCI event wait (`hci_recv_event` after every chunk,
  `bt_patch_acks_done` counter) + erased-flash (`0xFF…`) guard rc=−10. Retry-on-ACK-timeout
  vs stock ME walker still not implemented.
- **HCI script params47:** byte map exact (plens sum 46 of 47 B; byte 46 unused).
  **In-tree now:** full 47-byte stock LID79 (`MP33_004`) defaults extracted from
  `secmain.bin @0xF03697D0` into `bt_lid79_default[47]`; `bt_lid79_build_params()` patches
  [0..1]=`0x6261` LE and [2..5]=tick word (`~0` if 0) per stock fn `0x103054D8`. At runtime
  `btpatch seq` prefers the device's own FTL record (`nor_ftl_read_file("NVRAM/NVD_DATA/MP33_004")`)
  and falls back to sec-main defaults (`BTPARAMS src=FTL|SECDEF`). Whether device FTL record
  exists / differs is a `btnvr` HW question. §11.0's `FC7C` is a typo (dump+code: `FC7D`).
- Original `btpatch.patch` (now integrated in adapted form) added `btif_rx_pump()` + `rxtot` +
  `btpatch` v2 command. **Flash-build only** (`btif.c` not in RAM_SRCS) — HW test needs `fw_flash_gfh.bin`.
- **Still entirely missing (host stack):** everything above HCI transport — Inquiry/Create
  Connection, ACL/L2CAP, RFCOMM, SDP, pairing/bonding + `@BT`/DEVDB/COD persistence,
  HFP/HSP & A2DP profiles, SCO audio routing, engineer AT (`+EBTAT:`). Stock bodies are
  mapped in §11.1/§11.1.5/§11.2; zero implementations exist in `firmware/` (no BT UI either).
  Also fragile: patch reads stock XIP flash @`0x1007C9E6` directly — survives only while
  that flash range isn't erased by our images (bundle/stream it if that changes).

---

## 10. Assets & strings inventory (T3c, 2026-12-13)

Deliverables: `/tmp/opencode/re_work/assets_strings/` — `strings_ascii.txt` (33,148 rows,
sha256 `3f1b0e729c11828c93918024dfc8804f6150c664e979fd189f0dc1c4c828ce92`), `strings_utf16.txt`
(103 Tier-A rows), `ASSETS.md`, `gen_assets_strings.py` (stdlib-only, deterministic rerun).

- **ASCII (≥4, offset-tabbed, whole image):** 33,148 rows (≥6: 6,073; unique ≥4: 30,829).
  Per partition ≥4: primary 7,516 · secondary-ALICE span 23,960 (compressed-byte background,
  flagged) · EXT 251 · BL1 64 · LAVAMOD2 25 · FTL/NVRAM 1,325 (redacted) · erased tail **0**.
- **UTF-16 (primary plaintext only):** 103 rows (63 unique texts; 86 are LE/BE shift overlaps).
  Genuine: USB descriptors `Lava A3`/`Mass Storage`/`COM(comm_if/data_if)`, `Screenshot`,
  charset tables @`0x07C788/930`. **Indic probe: 0 candidates in plaintext** — real packs are
  Island-B chunks 52–60 / sec-main shaping (§4), not dump plaintext.
- **Magic scan:** GIF89a **0 plaintext hits image-wide**; PNG signature ×2 (decoder constants);
  JPEG `FFD8FF` ×5 (2 real FAT JPEGs in FTL — offsets in ASSETS.md, payloads not extracted — plus
  constants/coincidences); single dead RIFF template @`0x0BD768` (PCM 8000 Hz 16-bit, `data_len=0`);
  BMP header-validated 0; MThd/AMR/ID3/Ogg/FLAC 0. **Doc correction:** §13.1's GIF/JPEG/WAV
  offsets are *decompressed sec-main dest-relative* (`0x10ED90`/`0x111E2C`/`0x129E30`), not flash
  offsets — the bytes there in `dump.bin` are compressed chunk1 data. MTK proprietary image/font
  formats have no documented magic; the registry/magic-compare table @`0x0BAE7D–0x0BAEFF` is
  annotated in ASSETS.md instead of inventing signatures.
- **Entropy:** per-4 KiB (1,024 blocks → 73 runs) + per-64 KiB tables match FLASH_MAP
  region-for-region (primary code ~6.5–7.0, islands/ALICE ~7.9–8.0, FTL/NVRAM mean H=2.163,
  tail single `0xFF` run).
- **Redaction (audited):** NVRAM region rows: 1,314 emitted as `<REDACTED_NVRAM>` (offset+len
  only); 11 allowlisted field-name rows pass (`NVD_IMEI` incl. @`0x2BDC40`, `CALIBRAT` incl.
  @`0x2BDC60` + FTL generations). The generator asserts redaction on every run, and
  interval-intersecting strings are redacted wholesale.

---

## 11. Hardware probes — done, closed, and next-session plan (T4, 2026-12-13)

Deliverable: `/tmp/opencode/re_work/hw_probes/PROBE_MATRIX.md` (373 lines,
sha256 `12a54b1d59ae2b981f4d9dfef38e39934e0744b5508732928c079b963c63efe4`).

**Safety first:** full `DENY_WRITE` table (mirrored host `lava_dbg.py:38-52` + device
`main.c:694-708`): RTC latch, PMU incl. STRUP, EMI_REMAP, WDT, USB ctrl, IOCFG/CLK, PLL,
clock gates, CACHE/MPU, vectors, XIP flash; side-effect reads refused (USB/BTIF/I2C/LCD FIFOs,
GPT_STA). No probe below needs a denylisted poke.

**Already answered — do not re-run:** P1 I²C scan (0 ACKs), P2 `cam9` as-is, P3 AUX headset hunt,
P4 DIN baseline, **P5 vibrator (closed N/A — motor not populated, LDO works, ×2)**, **P6 SD
CMD17 (resolved via PIO — div32 sig-verified, MBR byte-exact)**, P7 AFE base, P8 BTIF idle,
P9 calibrations, SPI dump (unused), §14.1 preset-dict HW dump (superseded by static decode).

**Next session, priority order:**

1. **Camera cam10 (P1):** reuse cam9's proven PowerOn prefix (VCAMA `PMU+0x130|0x0801`, CMPDN
   pulse, CAM bit29, MCLK mux) + exact stock `0x1004903C`/`0x100454A0` fields (TX div-1=32/
   presc-1=1 → `+0x20`; RX masked-0/presc-1=7 → `+0x48`); replace `cam9_poll()` with `+0x0C`
   waveform sampling (0–127 back-to-back, then decimated) across correct-slave/wrong-slave/
   no-start controls on both pin groups; 5-row decision tree (FIFO artifact vs real clear→set
   vs inverted vs NACK vs stuck-low); ID criteria `BA`/`6153`. `*0xF0108830` is a stock-RAM
   pointer — replicate by value, not address.
2. **FM (P2):** existing `fminit`/`fmstat`/`fmr`/`fmw` sequence with expected readbacks from the
   31-entry table finals (`03=F6ED, 15=0D80, 16=0046, 17=092A, 60=000F…`); NEW `fmprobe` gated on
   transcribing the ALICE_2 power sequence (`dec 0xEE5A4/0xEE614`) — no invented PMU pokes.
3. **Panel ID (P3, 30 s):** `state lcdid` / boot `panel=%u id=%04X` (`89F0`=ST7735S,
   `9108`=GC9106); `gpin 47` invalid (runtime-muxed) — `lcd_read_gpio47()` is the only strap method.
4. **BT LID79 params (P4):** read-only `nor` dump with privacy protocol (record len/FNV/nonzero
   count only); B1 descriptor sanity @flash `0xC1B10` (LID `0x004F`, recsize `0x2F`), B2 backup-pool
   scan, B3 FTL `MP33_004` reconstruction (expected absent → manager-default verdict).

**Closures:** headset thresholds superseded by GPIO52/DIN1-bit20 (optional 1-min confirm);
SD DMA: PIO verifies end-to-end and stays production; the DMA experiment
(`sd_read_sector_dma_ex` + `sddma` chan/ctrl sweep, in-tree since the RE2 worktree
was merged) still needs its `match=1` HW verdict before promotion; vibrator N/A. Session run-order + recording template in §7
of the matrix (payload size, charger/headset/SD state, external raw-output path per capture).

---

## 12. Custom firmware (`firmware/`) vs stock — state of recreation

The in-tree firmware is an **independent BareOS-style implementation driven by this RE**, not a
stock-source recreation (stock UI/Nucleus/GSM bodies are not cloned; see §8 priorities).
HW-verified: boot slot + GFH packing, RTC latch/battery cold-boot, clocks/MPLL `o0–o4`, LCD both
panels + backlight, keypad, USB CDC console, AUXADC battery/charger, torch, SD PIO FAT32
(read-only; subdir browsing + range reads; DMA experiment via `sddma`, §7), internal FTL/FAT12
read-only reader (`nor_ftl_read_file`, console-only), FreeRTOS scheduler (default ON, SWI
freeze fixed), headset GPIO detect, audio amp beep/click, log + USB debug console v2
(`lava_dbg.py`).
Partial/stubbed: I²C HW transfer (full reg map UNKNOWN), FM transport + init table (chip silent,
§11), AFE PCM/DAC path, BTIF polled transport + patch download/script (in-tree, HW verdict
pending — §9), NOR writes disabled, LCD DMA quarantined. Missing: camera driver (probe-only), GSM L1/L2/L3+SIM
(LAPDm spec port only, no L1 transport), BT profiles/A2DP/SCO/pairing, media codecs/players,
stock MMI screens/menus, FTL writes. Four-layer rule (`boot/hal/services/main.c`) enforced by
`firmware/tools/check_layers.py` (`make check-layers`, currently passing).

---

## 13. Coverage accounting (what "done" means per layer)

| Layer | Status |
|---|---|
| Byte/region map (flash, GFH, compressed-container inventory) | ~95–100% (residual §4.4 open) |
| Decompression of embedded images | sec-main + ALICE_2 byte-exact; DCMG 5/5; Island A 15/15; Island B 60/60 |
| BROM/BL1/EXT function inventory | 1,238 functions, ~44–66% byte coverage, pseudocode for boot-critical paths |
| Primary function inventory | 3,637 functions, 26.68% code identified, 27.00% residual (gap-close run) |
| Peripheral/register behaviour | mapped + mostly HW-verified (§6) |
| GSM/BT bodies | located + dispatch/tables mapped; transcription backlog defined; bodies not yet transcribed |
| Asset/string corpora | regenerated, redacted, reproducible |
| HW-only runtime values | probe matrix ready (§11); camera/FM/BT-params/panel-ID open |

---

## 14. Corrections & errata to earlier docs (authoritative list)

1. §8 prose ALICE_2 size "1,571,070 B" → **1,571,040 B** (sha-validated, §4.2).
2. Island B "chunks 44–51 (3,958 ea)" → chunk 51 is **1,426 B** (§4.4).
3. §13.1 GIF/JPEG/WAV offsets are **decompressed sec-main dest-relative**, not flash offsets (§10).
4. §12.2 "LAPDm not found" → **superseded by §13.7**; builders verified (§8).
5. §8/§12 "sec-main blocked on HW preset-dict dump" → **resolved statically** (§13.1 + §4.1);
   the HW v1 capture read the wrong (never-read) segment.
6. §11.0 `FC7C` → **`FC7D`** (dump + code agree).
7. Seeds: `0x1000B478` is Thumb; `0x10019E08` is a string, entry is `0x10019E10` (§3.2).
8. §10 table rows for SD ("CMD0 timeout ❌") and I²C are superseded by §14.2-P6/P9 + README
   (SD PIO verified end-to-end; HW I²C proven). §9.6 checklist items 1/3/9 partially closed.
9. Primary code fraction "11.12%" (Run 1) was a **lower bound**; gap-close measurement is
   **26.68% identified + 27.00% residual** (§3.2). Quote both with their methods.

---

## 15. Open gaps & next steps (ordered)

1. **Primary residual (204 KB, 27%):** separate true code clusters (`0x1004D968`, `0x1006176C`,
   `0x10040CD0`…) from data (BT patch blob surroundings, font tables). Caveat: gap-close
   prologue/linear seeds can false-positive inside data blobs — spot-audit `0x1007C9xx–0x10083xxx`
   classified-as-code ranges before trusting boundaries there. Transcription priorities §3.3.
2. **Island-B residual blob** `0xB1B20–0xBA253` (34,611 B): identify encoding (preset-dict LZMA?
   ALICE variant? encrypted/compressed BT-related?). Saved raw + hashes in §4.4.
3. **GSM byte-verification:** re-check T2a's doc-sourced VAs against regenerated
   `secmain.bin`/`alice2_decomp_translated.bin`, then transcribe in T-01…T-54 order;
   settle LAPDm RX parser + SIM ATR bodies.
4. **BT:** `btpatch` is integrated in-tree — run `btpatch down`/`btpatch`/`btnvr` on HW
   (`HW_TEST.md` sequence): does RX emit Command Complete/script events after patch?
   Is `BTIF_CTRL=1` (RXIE) or DMA ch15/16 required? Does `MP33_004` exist in device FTL?
   Then host stack (L2CAP/RFCOMM/profiles/pairing, §9) remains entirely to implement.
5. **HW session:** cam10 → FM `fmprobe` → panel ID → BT params (§11), recording per template.
6. **Never-recoverable (accept):** MTK signing key (BL1/EXT re-signing impossible — unsigned
   slot is the only path), per-device IMEI/calibration/BD_ADDR values (structure only),
   original source names/comments/build system/asset generators, DSP microcode beyond
   sec-main+MMIO evidence, runtime-only values list (§11).

---

## 16. Artifact index (2026-12-13 campaign; all under `/tmp/opencode/re_work/`)

| Track | Dir | Key artifacts (size / sha256 prefix) |
|---|---|---|
| Coordinator | `TRACKING.md` | roster, hashes, anomaly log (user parallel edits confirmed) |
| T3a sec-main | `secmain_regen/` | `secmain.bin` 1,470,428 B `9d303042c11cd2ff…`; `REPORT.md`; `unicorn_mtk_secmain.py`; dict copies |
| T3b ALICE/islands | `alice2_islands/` (190 files, ~11 MB) | `alice2_decomp_translated.bin` 1,571,040 B `f236ca9051d8926e…`; `MANIFEST.md`; `tools/unalice.py`, `tools/regen.py`; `dcmgbody/`, `island_a/`, `island_b/` |
| T1a primary | `primary_inventory/` | `functions.csv` 3,637 rows `a53ad1e6eb6d3250…` (Run-1: `functions_run1.csv` `163038a7…`); `gaps.csv` `95d26556…`; `summary.json`; `sweep_gap.py` (gap-close), `sweep.py` (Run 1) |
| T1b BROM/boot | `brom_boot/` | `functions.csv` 1,238 `39778f17…`; `NOTES.md`; `INVENTORY.md` `9167208d…`; `disasm/` (1,084 files) |
| T2a GSM | `gsm_backlog/` | `BACKLOG.md` `73ef8fc5…`; `gsm_msgids_tables.csv` (76 rows) `e2817428…`; `LAPDM_RESOLUTION.md` |
| T2b BT | `bt_patch/` | `AUDIT.md` `9bb9070b…`; `btpatch.patch` `a5552f93…` (integrated in adapted form in-tree 2026-12-13); `HW_TEST.md`; `BUILD_CHECK.md/.log` |
| T3c assets | `assets_strings/` | `strings_ascii.txt` 33,148 rows `3f1b0e72…`; `strings_utf16.txt` `85d37f92…`; `ASSETS.md` `cdbcb76d…`; `gen_assets_strings.py` |
| T4 HW probes | `hw_probes/` | `PROBE_MATRIX.md` 373 lines `12a54b1d…` |

## 17. Reproduction (regenerate the evidence)

```sh
# ALICE_2 + DCMGBODY + islands (fetched unalice.py lives in alice2_islands/tools/)
python3 /tmp/opencode/re_work/alice2_islands/tools/regen.py        # asserts EOF/size/consumed per chunk

# Sec-main (byte-exact): Unicorn MTK decoder + 0x1002F688 retranslation
python3 /tmp/opencode/re_work/secmain_regen/unicorn_mtk_secmain.py # see REPORT.md for arg reconstruction
sha256sum /tmp/opencode/re_work/secmain_regen/secmain.bin         # expect 9d303042c11cd2ff…a32

# Primary inventory (gap-close; deterministic — two runs byte-identical)
cd /tmp/opencode/re_work/primary_inventory && python3 sweep_gap.py

# BROM/bootloader inventory
python3 /tmp/opencode/re_work/brom_boot/analyze.py

# Assets/strings (stdlib-only)
python3 /tmp/opencode/re_work/assets_strings/gen_assets_strings.py /home/armevox/lava/dump.bin
```

Cross-references: `docs/STOCK_RE.md` (deep RE narrative §1–14), `docs/HARDWARE_NOTES.md` §10,
`docs/HARDWARE_NOTES.md`, `docs/DESIGN.md`, `docs/SCHEDULER.md`, `docs/BUILD_AND_FLASH.md`,
`docs/HW_PROBES.md`, `docs/reports/RE2_CONSOLIDATION.md`, `docs/DESIGN.md` §Apps, `README.md` (status checklist).
