# Tier 3 — Required info pack (copied/distilled for cold-start work)

Everything needed to replace the stock MMI task body while keeping the other
40 stock tasks. Distilled 2026-12-16 from `docs/STOCK_RE.md`,
`docs/HARDWARE_NOTES.md`, `docs/reports/RESEARCH.md`,
`docs/reports/RE2_CONSOLIDATION.md`, `docs/reports/GSM_RESEARCH.md`,
`docs/reports/re2-artifacts/xdump/REPORT.md` + `tasks_lava.csv`, and
`MPU_RESEARCH.md`. Where this file and those sources disagree, RE2 wins.
Confidence: **V** = byte-verified in dump/disassembly, **U** = unresolved.

## 1. Flash map & signing boundary (V)

| Flash off | XIP VA | Size | Contents | Rule |
|---|---|---|---|---|
| `0x000000` | `0x10000000` | `0x800` | `SF_BOOT` header | never touch |
| `0x000800` | `0x10000800` | `0x1EB8` | BL1 GFH `sig_type=1` | signed — MTK key absent from dump, cannot re-sign |
| `0x002800` | `0x10002800` | `0x7508` | EXT_BOOTLOADER GFH `sig_type=1` | signed — same |
| `0x00A000` | `0x1000A000` | `0xB8FDC` file_len | Primary MAUI GFH, `sig_type=0` (unsigned) | **patch point** |
| `0x00A5B0` | `0x1000A5B0` | to `0xC2FDC` | Primary MAUI ROM, plaintext Thumb (entry word `0xE59FF018` = `LDR PC,[PC,#24]`) | patch in place, same length |
| `0x00C2FD8` | `0x100C2FD8` | `0x404` (1,028 B) | `0xFF` padding before secondary GFH (*verified this session: all-FF run*) | **code cave candidate** (see §6) |
| `0x00C33DC` | `0x100C33DC` | `0x1F13B0` | Secondary GFH + ALICE body (chunk1/sec-main @`0xC344C`, DCMGBODY @`0x16CC20`, ALICE_2 @`0x17F5E0`) | do not touch for Tier 3 |
| `0x2B4800` | `0x102B4800` | `0x800` | `LAVAMOD2` vendor stub | already referenced — avoid |
| `0x2B5000` | `0x102B5000` | `0x49000` | FTL/FAT12 + NVRAM (`NVD_IMEI`, `CALIBRAT`) | never overwrite; IMEI/RF values bit-preserve |
| `0x300000` | `0x10300000` | `0x100000` | erased tail (`0xFF`) | future payload room (XIP exec **U** — probe needed) |

GFH `FILE_INFO` fields that matter: `sig_type` u8 @`+0x1B` (0=none, 1=SHA-1),
`load_addr` @`+0x1C`, `file_len` @`+0x20`, `offset` @`+0x28`,
`jump_offset` @`+0x30`. Entry = `load + jump_offset` = `0x1000A5B0`.
EXT validator @`0x1000339C` checks bounds/`file_type` and **skips SHA-1 when
`sig_type==0`** — code-verified, the basis of all patching here.
Signed images carry `MTK_FEND` + SHA-1[20] trailers (BL1/EXT verify OK).

## 2. Boot chain (V) — what runs before/at MMI

```
BROM reset 0xFFF0003C (sp=0x70003F58)
→ SF/BRLYT parse → SHA-1 verify + copy BL1 to SRAM 0x70006000 → "Jump to BL"
→ BL1 scatter-load → EXT_BOOTLOADER XIP 0x10002860 (Thumb main 0x100028BC,
  SRAM veneers 0x70005xxx)
→ EXT validates primary GFH (no hash check, sig=0) → conditional
  STRH 3,[0xA0510000] (EMI_REMAP=3) @0x10008B3E → bx r0 @0x100099FC
→ MAUI entry 0x1000A5B0 (8× LDR PC vectors; mode-3 bank-0 literals)
→ MAUI reset @0x1000A670: copy 64 B vectors to 0x0; save lr/sp @0x70008300;
  stage 128 B table SRAM 0x70004040 → 0x003FB000; per-mode stacks
  (IRQ 0x70009474, SVC/ABT 0x70009C74…)
→ stage-2 init @0x1000B414: 14 stub calls + 0x1000B800 bring-up
  (includes alice wrappers: ALICE_2 HW-decompress → scratch 0x1024C800,
  sec-main LZMA → PSRAM dest 0xF02684CC) → scheduler dispatch blx 0x100429F0
```

Preservation list for any hook: vector copy, SRAM staging table, per-mode
stacks, `EMI_REMAP=3` (set by EXT, *not* by MAUI reset — a flash-booted
payload inherits it; a simple_da RAM boot does **not**, §14.1 of STOCK_RE).

## 3. Task table — the Tier-3 patch target (V)

Header @ flash `0x64418` (VA `0x10064418`): `{1, 108, 205, hash64, 0x44}`.
Table @ `0x64430` (VA `0x10064430`): **108 records × 24 B**
`{name_ptr, queue_ptr, queue_depth, stack_size, entry_ptr, flags}`.
`entry_ptr == 0xF0F0F0F0` = not created (67); **41 created**.
Full verbatim table: `docs/reports/re2-artifacts/xdump/tasks_lava.csv`.

### MMI record (index 57)

| Field | Value | File offset |
|---|---|---|
| record VA | `0x10064988` | `0x64988` |
| name_ptr | `0x100BAA01` ("MMI") | +0 |
| queue_ptr | `0x100BAB91` ("MMI Q") | +4 |
| queue_depth | 170 (`0xAA`) | +8 |
| stack_size | 6144 (`0x1800`) | +12 |
| **entry_ptr** | **`0x1024D7A9`** (ALICE stub RAM, Thumb) | **+16 → file `0x64998`** |
| flags | `0x05001E00` | +20 |

Entry kinds (V): most created tasks enter via per-build ALICE stub RAM
(lava `0x1024Dxxx`); some direct primary Thumb (TST `0x1000FBCD`, GDC
`0x1000F95D`); some direct sec-main (`0xF0269xxx`: USB, FT, L1/L1_2/RR/RSVA);
IDLE always SRAM `0x700082CB`.

### Other records the replacement shell interacts with

| Task | Queue depth | Stack | Entry | Kind |
|---|---|---|---|---|
| NVRAM | 206 | 2048 | `0x1024D7B5` | alice_stub |
| MM | 42 | 1328 | `0x1024D79D` | alice_stub |
| SMS | 72 | 1152 | `0x1024D7D9` | alice_stub |
| SIM | 44 | 2096 | `0x1024D7CD` | alice_stub |
| L4 | 84 | 4096 | `0x1024D779` | alice_stub |
| CAL | 61 | 2048 | `0x1024D3A1` | alice_stub |
| FMR | 162 | 856 | `0x1024D719` | alice_stub |
| DRVKBD | 38 | 880 | `0x1024D755` | alice_stub |
| DRVBMT | 138 | 944 | `0x1024D6DD` | alice_stub |
| AUX | 148 | 700 | `0x1024D6D1` | alice_stub |
| USB | 58 | 2134 | `0xF0269171` | secmain |
| VFILE | 184 | 4096 | `0x1024D809` | alice_stub |
| FT | 6 | 3072 | `0xF02690ED` | secmain |
| GDI | 149 | 784 | `0x1024D749` | alice_stub |
| **MMI** | **170** | **6144** | **`0x1024D7A9`** | **alice_stub ← Tier-3 target** |
| GDC | 181 | 2976 | `0x1000F95D` | primary_thumb |
| GDD | 182 | 888 | `0x1024D73D` | alice_stub |
| MED | 64 | 3072 | `0x1024D785` | alice_stub |
| VIDEO (MED-V) | 205 | 3072 | `0x1024D791` | alice_stub |
| BT | 68 | 3424 | `0x1024D6F5` | alice_stub |
| IDLE | 255 | 512 | `0x700082CB` | sram |

(41 created total; remaining: TST, TR, IDLR, RATCM, RSVA, CC, CISS, RR,
CAL_LOW, L1, L1_2, BRT, AUDIO, L1AUDIO_SPH_SRV, FTC, FMT, UDX.)

Open question (§3.2 caveat): `stack_init_tasks()` strings live in ALICE_2 —
whether this primary table alone drives creation, or an ALICE_2 copy also
matters, is **U**. Probe 1 (below) settles it: if patching record 57 changes
behavior, the primary table is authoritative for entry selection.

## 4. Display path (V/U)

- Panel: ST7735S (`0x89F0`) / GC9106 (`0x9108`) / SANGLONG ST7735S-B
  (MADCTL `D8`, GPIO4 strap), 128×160 RGB565.
- Init streams (primary): ST7735S-A @`0x1002D38C`, GC9106 @`0x1002D010`,
  SANGLONG @`0x1002D874`; ID read `LCM_ID_Validation` @`0x10029714` → `0x89F0`.
- SIF regs: `0xA0450000` base; CMD `+0xF80`, DATA `+0xF90`; `LCD_SIF_CS`
  `+0x28` (clear bits[2:0] + readback between PIO writes — **never poll STA bit0**).
- ROI DMA sequence @`0x1001CA60`: INTEN=0, TEARING/GMC/FREERUN=0, ROI_CTRL=0,
  `ROI_CTRL=0x80000011`, CMD/DATA addrs `0xA0450F80/90`,
  `ROI_OFFSET=ROI_SIZE=(h<<16)|w` style, `LAYER0_CTRL=0x00100000`, pitch=w*2,
  `START=0→0x8000`, poll STA bit0 (timeout→err 6). LAYER1–3 never programmed.
- GDI FB: heap buffer in PSRAM (no fixed addr, no double-buffer in primary),
  128×160×2 = 40,960 B, pitch 256. Flip @`0x1001ABDC` reads
  `*(0xF009627C+0x20)` (w/h hard-coded 128/160); layer create @`0x1001C4F8`
  sets `desc+4=0xF009627C`. Single-vs-double buffering **U**.
- G2D: base `0xA0440000`, IRQ28 handler `0x10013D60`, kick `[+0x10]=1,[+4]=1`.
- HW JPEG: `gdi_image_hwjpg_v2.c` via GDI/IMGDEC mutex (no standalone base).
- MMI media registry @primary `0xBAE7D`: `.ab2 .gif .png .jpg .svg .bmp …`
  (MTK proprietary formats; zero raw PNG/GIF/BMP embedded in primary).
- Fonts: ISO-8859-1 bitmap sub-tables @`0xBAF90–0xBB208`, charmap
  @`0xBC487–0xBC75C` (primary plaintext); Island-A outline/index tables →
  PSRAM types 3/4/6 (consumer in ROM2/sec-main); `pixcomfontengine.c` in sec-main.

BareOS reuse: `firmware/hal/lcd.c` PIO push path is HW-proven and does not
need GDI. With MMI replaced, nothing else draws — direct SIF is conflict-free.

## 5. Input, power, telephony surfaces (V)

- Keypad: KPD @`0xA00D0000` (`STATUS+0x00`, `MEM1..5 +0x04..0x14`, active-low).
  BareOS `hal/keypad.c` polls this directly — proven. DRVKBD posts key ILMs
  to MMI Q; a replacement entry may poll MMIO instead and ignore the queue.
- END/POWER is **not** a matrix key: analog-die sense via `0x10025CAC`
  (`[0xA0730048]` bit0).
- Backlight: PMU ISINK0–2 @`0xA0700C00/C10/C20` (bits[6:4]=step, bit0=EN),
  KPLED @`+0xC80`. Exact level→step table `{4,8,12,16,20,24,32,40,48}→{0..8}`
  @`0x10066A84` (RE2-solved). Torch = GPIO1 (HW) though stock byte-table
  names pin2 @`0x1006010E` — trust HW.
- Battery/charger: DRVBMT task + PMU CHR regs; BareOS `hal/pmu.c` +
  AUXADC path in `firmware/main.c` (`auxadc_read*`) already replicate the
  stock sequences. Headset = ACCDET (DCL51 @`0x1000DE0A`, `[0xA075000C+0x3C]`
  bit31) / GPIO52 DIN1 bit20 on this unit (HW-verified fallback).
- KAL/ILM idiom (V): tasks recv → tag dest-mod → `dispatcher(ilm)` → free
  unless `ilm+0 == 0x67` ownership sentinel. CC dispatch set
  `{0x343,0x342,0x33F,0x344,0x32A,0x3CFA,0x1BEB}`; SIM dispatcher ALICE_2
  `0x1025A25C` → 17 sec-main bodies (`0xF036xxxx` cluster, veneers).
  L4 arbitrates dual-SIM (dec `0xDD920`); engineer AT: `+ECHIP:MT6261M`,
  `+EMFM:`, `AT+EKEY`, `AT+CKPD=200`, `AT^MSDC`, `+MMI_STR:` @dec `0x47ACC`.
- MMI-facing services worth preserving: phonebook (`mmi_phonebook_*` in
  ALICE_2), SMS (`SMS Q`, store `@SMSSimCust` in FTL), UCM headset keys.

## 6. Code cave in primary padding (new, session-verified)

- FF run: file `0xC2FD8–0xC33DC` (1,028 B, all `0xFF` verified 2026-12-16).
- Primary `file_len` ends at `0xC2FDC`; secondary GFH starts `0xC33DC`.
- Cave VA (aligned): **`0x100C3000`** (thumb `0x100C3001`), usable to
  `0x100C33DC` = 988 B without touching secondary.
- Caveats: (1) confirm no primary code references VA `0x100C2FD8–0x100C33DC`
  as data (literal-pool scan — patch tool asserts FF-only, not unreferenced);
  (2) bytes immediately before the FF run end `…1C FF 2F E1 FF FF FF FF 00 00 00 44 4E 45`
  (ARM `bx lr` + `DNE` fragment) — do not overwrite the prefix, start at `0xC3000`.

## 7. What NOT to do

- Never write `0x000000–0x00A000` (signed BL1/EXT; bad signature = no boot,
  recovery only via BROM DA if still enumerating `0E8D:0003`).
- Never overwrite `0x2B5000–0x300000` FTL/NVRAM; preserve IMEI/CALIBRAT
  bit-for-bit (device-unique; also legally sensitive).
- Keep GFH sub-header chain (7 headers to `0xA5B0`), `file_len`, `offset`,
  `jump_offset` byte-identical for in-place patches.
- Secondary-flash offsets ≠ runtime VAs (sec-main dest `0xF02684CC`,
  ALICE_2 scratch `0x1024C800`, runtime VA = dec_off + `0x1024C800`).

## 8. Probe ladder (success criteria per step)

| # | Patch | Payload | Pass = | Fail meaning |
|---|---|---|---|---|
| 1 | Record 57 entry → cave | Thumb spin `b .` (probe1) | Boots, GSM registers, panel dark, keys dead, USB mass-storage still answers | Entry not taken (ALICE_2 table authoritative) or task-entry ABI mismatch |
| 2 | Same entry | Draw test pattern via SIF PIO (`hal/lcd.c` port), poll KPD MMIO, echo keycodes | Pattern visible, keys echo, no corruption after minutes | Display ownership conflict (GDC/GDI still drawing) |
| 3 | Same entry | + PMU battery/charger poll, backlight keys | Live mV/charge state, backlight control | PMU ownership conflict with DRVBMT |
| 4 | Same entry | Recv/free ILM loop on inherited MMI Q; log msg-ids over USB CDC (own EP1) | Incoming-call/SMS ILMs observable + leak-free (queue depth stable) | KAL handle/ABI replication needed |
| 5 | Same entry | Telephony glue screens (call/SMS) on mapped ILM sets | Place/receive call, read SMS | Extend ILM mapping per §13.7 dispatch sets |

Flasher note: `lava_flasher.py [5]` validator requires payload entry word to
be an ARM branch — stock entry is `LDR PC,[PC,#24]` (`0xE59FF018`), so it
**rejects stock slot images**. Flash patched slots with `mtk_dump` directly
(pattern in `stock_mod/README.md`) until the flasher grows a tier-3 mode.

## 9. Key source pointers

- Flash/GFH/boot: `docs/STOCK_RE.md` §2; `docs/HARDWARE_NOTES.md` §10;
  `firmware/boot/mk_gfh.py` (field offsets).
- Task table: `docs/reports/re2-artifacts/xdump/tasks_lava.csv` (record 57),
  `docs/reports/re2-artifacts/xdump/REPORT.md` §3.
- Primary structure/islands: `docs/STOCK_RE.md` §3; loader `0x1000F0A4`.
- Secondary/ALICE/sec-main: `docs/STOCK_RE.md` §8, §13.1–13.3.
- FTL/NVRAM (read-only reference): `docs/STOCK_RE.md` §7;
  `docs/reports/re2-artifacts/ftl/REPORT.md`; reader in `firmware/hal/nor.c`.
- GSM/task architecture: `docs/reports/GSM_RESEARCH.md` §3, §13.7 of STOCK_RE.
- Cache/MPU runtime API (if shim needs regions): `MPU_RESEARCH.md` §4
  (descriptor API @`0x100C2408` cluster, primary-resident).
- Reusable BareOS drivers for payload code: `firmware/hal/lcd.c`,
  `keypad.c`, `pmu.c`, `usb_serial.c`, `sd.c` (all `-mthumb -ffreestanding`).
