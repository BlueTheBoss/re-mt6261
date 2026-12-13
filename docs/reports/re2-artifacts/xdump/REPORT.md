# MT6261D cross-dump comparison — GFH layout, build IDs, task tables

Dumps (all 4,194,304 B):

| dump | file | sha256 (full in `summary.json`) |
|---|---|---|
| lava (reference) | `/home/armevox/lava/dump.bin` | `104b56708d6a…` |
| nokia150 | `/tmp/opencode/sweep/nokia150.bin` | `61ece6bc74f4…` |
| u8clone | `/tmp/opencode/sweep/u8clone.bin` | `b9cb9dad6767…` |
| kidswatch | `/tmp/opencode/sweep/kidswatch.bin` | `464b924e6685…` |

Reference extraction: `/tmp/opencode/re_work/primary_inventory/primary.bin`
(VA `0x1000A5B0`, 756,268 B = Lava primary body) + `tasks.csv` (108 records).
Method: GFH chain walk (`MMM`, u16 size at +4 — verified against every
`jump_offset`), BRLYT descriptor parse, primary task-table location by
header + task-name pointer runs (Lava method, STOCK_RE §3.1/§12.3),
`unalice.py` (bitstring 5.0.0) for ALICE_2 where quick, plain LZMA1-Alone
for DCMG chunks and primary islands. Repo was read-only; all outputs are in
`/tmp/opencode/re2/xdump/`. No IMEI/NVRAM/FTL content was extracted (FTL
start/size below are GFH header fields only).

Marks: **V** = byte-verified in dump/decompressed output, **S** = strong
string/literal evidence, **U** = unknown/not reconstructed.

## Direct answer: which builds create GPRS data tasks?

**Kidswatch only (of the three with a primary table). Lava and Nokia 150
create none of PPP/SNDCP/LLC/DATA/SM/TCPIP/SOC/WAP. U8clone has no primary
task table at all (see §5) — its created set is U, with no TCPIP/SOC/WAP
evidence in any corpus searched.**

| task | lava (`_gsm`) | nokia150 (`_gsm`, 2020) | kidswatch (`_gprs`) | u8clone (`_gprs`) |
|---|---|---|---|---|
| PPP | not_created | not_created | not_created | U (no table) |
| SNDCP | not_created | not_created | **created** `0x10256A75` | U |
| LLC | not_created | not_created | **created** `0x10256995` | U (LLC timers in ALICE, S) |
| SM | not_created | not_created | **created** `0x10256A5D` | U |
| DATA | not_created | not_created | not_created | U |
| TCPIP | not_created | not_created | **created** `0xF02C32FD` | U (no TCPIP string anywhere searched, V-neg) |
| SOC | not_created | not_created | **created** `0xF02C32F1` | U (idem) |
| WAP / WPS | not_created / not_created | not_created / not_created | not_created / not_created | U |
| REASM | not_created | not_created | **created** `0x10256A45` | U |
| RATDM | not_created | not_created | **created** `0x10256A39` | U |
| ABM | not_created | not_created | **created** `0x10256841` | U |

So the `_gprs` label does **not** by itself mean the data plane is
instantiated: kidswatch instantiates LLC/SNDCP/SM/TCPIP/SOC (plus
REASM/RATDM/ABM) but still not PPP/DATA/WAP; u8clone is `_gprs`-labelled
yet shows no TCPIP/SOC/WAP/PPP strings and no primary table (V-neg, §5).
Both `_gsm` builds (Lava 2019, Nokia 2020) leave the whole GPRS chain
uncreated while creating the GSM voice path (below). Entry `0xF0F0F0F0`
= not created in all three primary tables (V).

GSM voice path created in all three tabled builds (V): `L1, RR, MM, CC,
CISS, SMS, SIM, L4, RATCM` (+ `L1_2, SIM_2` in the dual-SIM builds
Lava/Nokia; kidswatch is single-SIM/single-L1 — those records are absent
from its 105-record table, not merely uncreated).

## 1. GFH / flash layout per dump (V)

GFH FILE_INFO format (verified at every component below): `MMM\x01` +
u32 size `0x38` + `FILE_INFO\0\0\0`, file_ver u32 @+0x14 =1, file_type
u16 @+0x18, flash_dev u8 @+0x1A, sig_type u8 @+0x1B, load_addr u32
@+0x1C, file_len u32 @+0x20, max_size @+0x24, offset @+0x28, sig_len
@+0x2C, jump_offset @+0x30, attr @+0x34. Entry = load+jump. Subheader
chain walk (u16 size at +4) lands exactly on `start+jump_offset` for
every jump>0 component in all four dumps (V). Layouts **do** differ:

### lava (reference layout)

| flash off | type | sig | load VA | file_len | jump/entry | chain |
|---|---|---|---|---|---|---|
| `0x800` BL1 | `0x1` | 1 | `0x70006000` | `0x1EB8` (→`0x26B8`) | `0x140`→`0x70006140` | 6 subs →`0x940` |
| `0x2800` EXT | `0x2` | 1 | `0x10002800` | `0x7508` (→`0x9D08`) | `0x60`→`0x10002860` | 3 subs →`0x2860` |
| `0xA000` primary MAUI | `0x100` | **0** | `0x1000A000` | `0xB8FDC` (→`0xC2FDC`) | `0x5B0`→`0x1000A5B0` | 7 subs →`0xA5B0` |
| `0xC33DC` secondary | `0x108` | 0 | `0x100C33DC` | `0x1F13B0` (→`0x2B478C`) | 0 (body @+0x38) | FILE_INFO only |

BRLYT @`0x200`: boot_region `0x800`, main_region_end `0x9D08`, 2 desc.
Primary chain: FILE_INFO, MAUI_INFO (`0x130`), FLASH_INFO (`0x7C`,
FTL start `0x2B5000` size `0x49000`), CBR_INFO (`0x20`), CMEM_ID_INFO
(`0x20`), MBA_INFO (`0x4C`), CMEM_NOR_INFO (`0x340`). Secondary body:
chunk1 LZMA packed `0xA97DE`/unpacked `0x166FDC`, DCMG @`0x16CC20`
count 5, ALICE_2 @`0x17F5E0` slice `0x1351AC`.

### nokia150 (signed 2020 layout — primary NOT at 0xA000)

| flash off | type | sig | load VA | file_len | jump/entry | chain |
|---|---|---|---|---|---|---|
| `0x800` BL1 | `0x1` | **3** | `0x70006000` | `0x2338` (→`0x2B38`) | `0x368`→`0x70006368` | 8 subs →`0xB68` (incl. cert sub `0x214`) |
| `0x2C00` Nokia extra | `0xA` | 2 | `0xFFFFFFFF`* | `0x408` (→`0x3008`) | 0, offset `0x288` | 4 subs, magic **`MMM\x00`** variant; contains `NOKIA_Company_Outrun` @`0x2C40` (S: OEM/boot component, purpose U) |
| `0x3C00` EXT | `0x2` | **3** | `0x10003C00` | `0x13E68` (→`0x17A68`) | `0x6E4`→`0x100042E4` | 7 subs →`0x42E4` |
| `0x18400` extra | `0x301` | 3 | `0x10476128`* | `0x51C` (→`0x1891C`) | 0, offset `0x70` | 3 subs →`0x18470`, then high-entropy signed payload (U) |
| `0x28000` primary MAUI | `0x100` | **2** | `0x10028000` | `0x8FCB4` (→`0xB7CB4`) | `0xA70`→`0x10028A70` | **12 subs** →`0x28A70` (extra cert subs `0x214`×2 @`0x28238/0x2844C`, extra `0x48` @`0x28660`, `0x3C` @`0x28A34`) |
| `0xB7CB4` | `0x181` | 2 | `0x100B7CB4` | `0x16B20` (→`0xCE7D4`) | 0 | body starts `MR\0…` (U: resource piece) |
| `0xCE7D4` | `0x180` | 2 | `0x100CE7D4` | `0x121E4` (→`0xE09B8`) | 0 | body starts with build string (U) |
| `0x1241B4` | `0x182` | 2 | `0x101241B4` | `0x354` (→`0x124508`) | 0 | body starts `MR\0…` (U) |
| `0x1245B4` secondary | `0x108` | **2** | `0x101245B4` | `0x2729B0` (→`0x396F64`) | 0 | FILE_INFO only |

\* load fields as stored; `0xFFFFFFFF`/`0x10476128` are not flash VAs (U).
BRLYT: boot `0x800`, main_end `0x17A68`, **3 descriptors** (BL1 type1,
type `0xA` flash0 @`0x2C00–0x3008`, EXT type2 @`0x3C00`). Gaps:
EXT→type301 `0x17A68–0x18400`, type301→primary `0x1891C–0x28000`,
primary→181 contiguous, 180→182 gap `0xE09B8–0x1241B4` is `0xFF` (V).
FLASH_INFO FTL: start `0x398000`, size `0x60000`. Secondary: chunk1
packed `0x62585`/unpacked `0xBC078`, DCMG @`0x186BA0` count **18**,
ALICE_2 @`0x1973F8` slice `0x1FFB6C`. So the Lava layout assumptions
(primary @`0xA000`, EXT @`0x2800`, sig=0 MAUI) are **false for Nokia**
— it is a signed (sig_type 2/3), multi-component 2020 build (V).

### u8clone

| flash off | type | sig | load VA | file_len | jump/entry |
|---|---|---|---|---|---|
| `0x800` BL1 | `0x1` | 1 | `0x70006000` | `0x1B50` (→`0x2350`) | `0x140`→`0x70006140` |
| `0x2400` EXT (**not** `0x2800`) | `0x2` | 1 | `0x10002400` | `0x7A70` (→`0x9E70`) | `0x60`→`0x10002460` |
| `0xA000` primary | `0x100` | 0 | `0x1000A000` | `0x90794` (→`0x9A794`) | `0x5B0`→`0x1000A5B0` |
| `0x9AB94` secondary | `0x108` | 0 | `0x1009AB94` | `0x226130` (→`0x2C0CC4`) | 0 |

Primary chain identical in shape to Lava (7 subs, same offsets).
BRLYT main_end `0x9E70`. FTL start `0x2C4000` size `0x3C000`.
Secondary: chunk1 packed `0x109DE4`/unpacked `0x1E8038`, DCMG
@`0x1CA348` count 5, ALICE_2 @`0x1D7D5C` slice `0xE8F68`.

### kidswatch

| flash off | type | sig | load VA | file_len | jump/entry |
|---|---|---|---|---|---|
| `0x800` BL1 | `0x1` | 1 | `0x70006000` | `0x1E34` (→`0x2634`) | `0x140`→`0x70006140` |
| `0x2800` EXT | `0x2` | 1 | `0x10002800` | `0x7764` (→`0x9F64`) | `0x60`→`0x10002860` |
| `0xA000` primary | `0x100` | 0 | `0x1000A000` | `0x11D378` (→`0x127378`) | `0x5B0`→`0x1000A5B0` |
| `0x127778` secondary | `0x108` | 0 | `0x10127778` | `0x291150` (→`0x3B88C8`) | 0 |

Same 7-sub chain as Lava/U8. FTL start `0x3C0000` size `0x40000`.
Secondary: chunk1 packed `0x887B1`/unpacked `0x10BB80`, DCMG
@`0x1AFF90` count **18**, ALICE_2 @`0x1C5CB0` slice `0x1F2C18`.

All secondaries share the body header: word3 = DCMGBODY VA, word4 =
ALICE_2 VA, then chunk1 record `{1,3,0x18,packed,0,unpacked}` + LZMA1
header (`5C 00 00 40 00` + unpacked u64) (V). Chunk1 is the
preset-dictionary sec-main LZMA (plain liblzma fails — Lava §13.1
method needed; **not reconstructed here**, U for all four; packed/
unpacked sizes above are V from the header). DCMG entries are plain
LZMA1-Alone (V, decompressed below).

## 2. Build IDs / board strings (V)

From MAUI_INFO subheader (primary+0x38) and ROMINFO (`MTK_ROMINFO_v09`
in primary), plus the `BUILD_NO` block in primary:

| dump | board/project + binary (MAUI_INFO / ROMINFO) | build block |
|---|---|---|
| lava | `ZB1803_INDIA_PCB01_gsm_MT6261_S00.LAVA_A3_032_024_V3_0_M017_20191107_ENG_IN.bin` | `LAVA61M_2432_11C_HW`, `2019/11/07 15:07`, `BUILD_NO`=`11CW1352MP ZB1803_INDIA` @`0xBC937` |
| nokia150 | `GEMINIVAL61D_PCB01_gsm_MT6261_S00.GEMINIVAL_20_08_11_P1.bin` | `GEMINIVAL61D_HW`, `2020/09/18 12:26`, `BUILD_NO`=`NIKI61_LC GEMINIVAL61D` @`0xB0C61` |
| u8clone | `UMEOX61D_BT_11C_PCB01_gprs_MT6261_S00.WF05X_COB-7735S-ZJD-QCY-HLC-V08_143-20191101.bin` | `2019/11/01 18:55`, `BUILD_NO`=`11C UMEOX61D_BT_11C` @`0x8FF9C`; also `UMEOX61D_BT_11C_gprs` / `11CW1352MP UMEOX61D_BT_11C` @`0x94240` |
| kidswatch | `GPLUS61A_11C_NX9_PCB01_gprs_MT6261_S00.YJ_MY658_COB_61D_JXD9307_SOS_XYX_RQ_V1_20180824.bin` | `2018/08/24 18:29`, `BUILD_NO`=`11CW1352MP GPLUS61A_11C_NX9` @`0x11BF6F`; also `GPLUS61A_11C_gprs` @`0x1245D2` area |

So branch tokens: lava+nokia = `_gsm` (11C-era Lava, 2020 Nokia),
u8clone+kidswatch = `_gprs` (11C). Nokia has no `11C` token (newer
branch, `GEMINIVAL61D_HW`/`NIKI61_LC`).

## 3. Task tables (V, byte-verified)

Record format (all three tabled builds): 24 B
`{name_ptr, queue_ptr, queue_depth, stack_size, entry_ptr, flags}`,
entry `0xF0F0F0F0` = not created. Names resolved from primary ROM VAs;
a few records (CC/SM/DATA/AUDIO in Lava) have name_ptrs into sec-main
RAM (`0xF03C…`) — keyed here by queue name, as in the Lava inventory.

| dump | header flash off (VA) | header bytes | table flash off (VA) | count | created |
|---|---|---|---|---|---|
| lava | `0x64418` (`0x10064418`) | `01 00 00 00 6c 00 00 00 cd 00 00 00 39 65 36 02 05 1f 2b 34 44 00 00 00` = {1,108,205,hash64,0x44} | `0x64430` (`0x10064430`) | 108 | **41** |
| kidswatch | `0x651D4` (`0x100651D4`) | `01 00 00 00 69 00 00 00 ad 00 00 00 36 62 33 02 05 1c 28 31 41 00 00 00` = {1,105,173,hash64,0x41} | `0x651EC` (`0x100651EC`) | 105 | **44** |
| nokia150 | `0x865B0` (`0x100865B0`) | `01 00 00 00 28 00 00 00 70 00 00 00 d1 00 00 00` = {1,40,112,209} — **16 B header, no hash** | `0x865C0` (`0x100865C0`) | **112** | **45** |
| u8clone | — none found (§5) | — | — | — | U |

Verification (V): Lava re-parse matches
`/tmp/opencode/re_work/primary_inventory/tasks.csv` on all 108 records
(depth/stack/entry/created, 0 mismatches). For kids/nokia, every record
in range decodes with in-primary name/queue pointers (or sec-main
name_ptr + primary queue), and the byte at `table+count*24` in all
three dumps starts the following HISR-style 16 B struct
(`01 01 00 00 00 04 00 00 …`), confirming the counts — including
Nokia's, where count=112 is header word2 (word1=40 is not the count;
the 24 B-hash header format of Lava/kids does not apply) (V).
TCPIP name-pointer occurrences corroborate: lava `0x649B8`, kids
`0x6572C`, nokia `0x86B90` (V).

Created sets:

- **lava (41)**: NVRAM TST TR IDLR RATCM RSVA MM CC CISS SMS SIM SIM_2
  L4 RR CAL CAL_LOW L1 L1_2 FMR DRVKBD DRVBMT AUX USB BRT AUDIO
  L1AUDIO_SPH_SRV VFILE V2DEC VSRC FT FTC FMT GDI MMI GDC GDD UDX MED
  VIDEO IDLE BT
- **kidswatch (44)**: NVRAM TST TR IDLR RATCM **RATDM** MM CC CISS SMS
  SIM L4 RR **REASM SNDCP SM LLC** CAL CAL_LOW L1 FMR DRVKBD DRVBMT AUX
  USB BRT AUDIO L1AUDIO_SPH_SRV VSRC FT FTC FMT GDI MMI **ABM TCPIP SOC**
  GDC GDD UDX MED VIDEO IDLE BT (no RSVA/SIM_2/L1_2 records; VFILE/V2DEC
  present but not created)
- **nokia150 (45)**: lava's 41 **minus none**, **plus ISI, ISI_R, GSM_LM**
  (inserted after KMP, indices 54–56) **plus NEMO** (appended index 111).
  Indices shift by +3 after KMP vs Lava (e.g. TCPIP lava 59 → nokia 62),
  and by −3 in kidswatch before TCPIP (lava 59 → kids 56).

Entry kinds (V): most created tasks use per-build ALICE stub RAM
(lava `0x1024Dxxx`, kids `0x10256xxx`, nokia `0x10200xxx`), some direct
primary Thumb (e.g. TST/IDLR/GDC `0x100xxxxx`), some direct sec-main
(lava `0xF0269xxx`, kids `0xF02C32xx`, nokia `0xF02BA2xx` — L1/L1_2/RR/
RSVA/FT/USB, and in kids also TCPIP/SOC), IDLE always SRAM `0x700082CB`.
Per-record detail: `tasks_<dump>.csv`; cross-tab: `comparison.csv`
(110 distinct task keys; kids-only additions are creations, nokia-only
keys are ISI/ISI_R/GSM_LM/NEMO).

Notable per-record diffs (V, from CSVs): kids RATCM stack 656 (lava
656, nokia 1024), RR stack 1800 (lava 1536); nokia SIM stack 2640
(lava 2096), MMI stack 16348 (lava/kids 6144), GDC stack 4096 (lava
2976). These are config, not creation, differences.

## 4. Panel strings (V in primary; ALICE where noted)

| dump | evidence |
|---|---|
| lava | **Both** drivers in primary: `init_lcd_interface_GC9106` @`0x22E47`, `init_lcd_interface_ST7735S` @`0x22F31`, plus `ST7735S`/`GC9106`/`LCM_ID_Validation` @`0x34DCC` (V). ALICE_2 decompressed also has `GC6133_SERIALPowerOn` @ALICE+`0x65ACC` (S: GC6133 string present in sec code; panel-vs-sensor role U). No `7735` in build string. |
| nokia150 | No `7735/GC9106/GC6133/JXD` strings in primary (V-neg); only generic `LCM_ID_Check`, `Read LCM ID…`, `LCM_PATTEN_ID[2]` @`0x65BD4` (V). Panel model **U** from searched corpora (primary + ALICE decompressed; chunk1 not reconstructed). |
| u8clone | `7735` only inside build/COB strings: `WF05X_COB-7735S-…` @`0xA070` etc. (V). No `ST7735/GC9106/GC6133/init_lcd` driver strings in primary, ALICE decompressed, or DCMG chunks searched (V-neg). Panel **S** = 7735S-class per COB name, driver location U (likely chunk1/sec-main). |
| kidswatch | `JXD9307` in build strings @`0xA078` and in primary data @`0x65C39…`, `0x11BF3F`, `0x1255D5` (V). No `7735/GC9106/GC6133` in primary or ALICE decompressed (V-neg). Panel **S** = JXD9307 per COB name (cf. `COB_61D_JXD9307`), driver U. |

`GC6133` appears only in Lava ALICE (above); it is absent from all
primary plaintexts searched (V-neg).

## 5. U8clone: no primary task table (V-neg searches, created set U)

U8clone's primary is the same framework (identical entry bytes,
ROMINFO @`0xA8C0`, 7-sub GFH chain) yet contains **no** task-config
table in Lava/Kids/Nokia form. Searches (all V-neg unless noted):

- No task-name/queue strings in primary: `TCPIP/SNDCP/LLC/PPP/WAP/SOC/
  NVRAM/MMI Q` = 0 hits whole-dump; `' Q\x00'` in primary = **0**
  (kidswatch primary: 101); UTF-16 variants also 0.
- `0xF0F0F0F0` sentinel: **0 occurrences in the entire 4 MB dump**
  (lava 69, kids 64, nokia 73 in primary).
- Header scan `{1,N,…}` + record-shape scoring: 0 candidates;
  generic 24 B record-run scan: no run ≥15 except zero padding.
- ALICE_2 decompressed (1,192,908 B, `u8alice/alice-py.bin`): no
  `TCPIP/SNDCP/WAP/PPP/SOC/stack_init` strings; **does** contain
  `LLC_ACK_TIMER` @`0x4770`, `LLC_SIG_TIMER`, `SND_TIMER` @`0x25C8`,
  `SM_TIMER` @`0x23B0` (V) — LLC/SND/SM modules compiled into ALICE (S),
  but timer presence ≠ task creation.
- `stack_init_tasks` code is **not** in U8 ALICE; it is in DCMG chunk
  entry2 (dest `0xF017F820`, unpacked `0x5DC8`): warning strings at
  chunk+`0x31D`, `cc_base_timer`/`RAC_Base_Timer` also there (V).
  That chunk contains no `F0F0F0F0` run (1 incidental hit) and no task
  names; its table pointer (if any) resolves to sec-main RAM globals
  (`0xF005/0xF006…` literals) — unresolved (U).
- Primary LZMA islands (64 headers) and all 5 DCMG chunks decompressed
  (plain LZMA1-Alone): no TCPIP/task-name hits except the DCMG2
  stack_init strings above (V-neg).

Remaining unexplored corpus: secondary chunk1 sec-main (preset-dict
LZMA1, packed `0x109DE4`, unpacked `0x1E8038`) — plain liblzma fails
(corrupt input, as expected; Lava needed MTK-decoder emulation with
ALICE-preset-dict). In Lava that corpus likewise contains no table
(table is primary-delivered), so U8's table — if it exists in the same
architecture — is most plausibly inside chunk1 or in a non-24B/
non-pointer format in primary. **U8 created/not-created per task:
unknown (U).** Inference (S): no evidence U8 instantiates
TCPIP/SOC/WAP/PPP/DATA; LLC/SND/SM code presence in ALICE is the only
positive GPRS-module evidence.

## 6. MAUI branch / module differences (V/S)

Two independent partitioning axes:

1. **`stack_init_tasks` + RAC/cc timers location:**
   - In **ALICE_2** (at ALICE+~`0x4C7`): lava (`0x699/0x6CD`),
     nokia (`0x1129/0x115D`); their ALICEs have `RAC_Base_Timer`/
     `cc_base_timer` and **no** LLC/SND/SM timers.
   - In a **DCMG code chunk** (dest `0xF01xxxxx`): u8clone entry2
     (dest `0xF017F820`), kidswatch entry10 (dest `0xF01CF900`, strings
     at chunk+`0x3D89`); their ALICEs have LLC/SND/SM timers and no
     RAC/cc timers, no stack_init strings.
   Kids (this family) still has a primary table; U8 (this family) does
   not — so axis 1 alone does not explain U8.
2. **DCMG count:** 5 (lava, u8clone) vs 18 (nokia, kidswatch — many
   tiny `0x2C`-unpacked chunks to a shared dest, plus the usual
   `0x2394`/`0x7340`/`0x548C` chunks). Cross-cuts axis 1.
3. **Signing:** lava/kids/u8clone primary+secondary sig=0 (unsigned,
   BL1/EXT sig=1 SHA-1); nokia primary/secondary/extra sig=2, BL1/EXT/
   type301 sig=3, with cert subheaders (`0x214` subs) in BL1/EXT/primary
   chains and the extra `MMM\x00` type10 + type301/180/181/182
   components (V).
4. **Task-table header format:** 24 B `{1,count,?,hash64,?}` (lava,
   kids) vs 16 B `{1,40,count,209}` (nokia) (V).
5. **Module inventory in table:** kids drops RSVA/SIM_2/L1_2 (single
   SIM/L1) and creates the GPRS chain + ABM/RATDM/REASM; nokia adds
   ISI/ISI_R/GSM_LM/NEMO; lava is the dual-SIM baseline with GPRS chain
   present-but-uncreated. All three create the same GSM voice core.
6. **ALICE sizes:** slice/decompressed — lava `0x1351AC`/1,571,040 B
   (reference), u8clone `0xE8F68`/1,192,908 B, kidswatch
   `0x1F2C18`/2,515,212 B, nokia `0x1FFB6C`/2,583,592 B (V; decompressed
   by `unalice.py` in `u8alice/`, `kidsalice/`, `nokiaalice/`).

## 7. Deliverables & reproducibility

In `/tmp/opencode/re2/xdump/`:

- `REPORT.md` (this file), `summary.json` (all parsed GFH/build/task/
  panel/ALICE data incl. full sha256s), `extract.py` (regenerates CSVs
  + summary.json read-only).
- `tasks_lava.csv` (108), `tasks_kidswatch.csv` (105),
  `tasks_nokia150.csv` (112), `tasks_u8clone.csv` (header only — no
  table found, §5), `comparison.csv` (110 tasks × 4 dumps; u8clone
  column = `unknown` throughout).
- `u8alice/`, `kidsalice/`, `nokiaalice/`: ALICE_2 slices, unalice logs,
  decompressed `alice-py.bin` (+ raw stream), U8 DCMG2 decompressed.

Caveats: sec-main entry VAs (`0xF02…`) and ALICE stub VAs
(`0x102…`) are RAM addresses after secondary decompression — their
bases differ per build and are reported as stored. Chunk1 sec-main
was not reconstructed for any dump (preset-dict LZMA; packed/unpacked
sizes in §1 are header V, contents U). Nokia type301/180/181/182 and
type10 purposes are U beyond the header/string evidence noted.
