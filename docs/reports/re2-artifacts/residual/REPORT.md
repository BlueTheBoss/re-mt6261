# Primary MAUI residual audit — classification of the 27% unknown + gap-close false-positive audit

Date: 2026-12-13. Scope: primary image (`primary.bin`, 756,268 B, VA `0x1000A5B0–0x100C2FDC`,
sha256 `d05b9e56…7dc92`, matching `summary.json` carve hash; `functions.csv` sha256
`a53ad1e6…89489b`, matching RESEARCH §3.2). Inputs read-only from
`/tmp/opencode/re_work/primary_inventory/` (`functions.csv` 3,637 rows, `gaps.csv`, `tasks.csv`,
`summary.json`, `sweep_gap.py`) and `/home/armevox/lava/dump.bin` (via the carve). This audit
wrote nothing under `/home/armevox/lava`. Tooling: python3 + Capstone 5.0.7 (as in `sweep_gap.py`).
Confidence marks: **V** = verified by disassembly + caller/pointer evidence, **S** = suspected
(strong partial evidence, entry/traversal incomplete), **U** = unresolved.

Outputs in this directory: `functions_addendum.csv` (35 rows), `bt_audit.csv`, `bt_boundaries.csv`,
`cluster_summary.csv`, `accounting.json`, `bt_disasm.txt`, `gap_disasm.txt`, `gap_hunt.json`,
scripts `analyze.py` (v1, superseded), `analyze2.py` (main audit), `finalize.py` (accounting +
addendum generation). Re-running `analyze2.py` then `finalize.py` reproduces all artefacts.

## 0. Headline

| Metric | Before (gap-close, published) | After this audit (verified tier) | After + probable tier* |
|---|---|---|---|
| Known code bytes | 201,782 (26.68%) | **219,702 (29.05%)** | 324,679 (42.93%) |
| Unknown residual bytes | 204,172 (27.00%) | 185,586 of it reclassified as code; 26,503 B is BT patch; see §5 | — |

\* Probable tier = residual bytes reached by a *correct* traversal (conditional branches followed)
of the existing 3,637 csv seeds, excluding BT payload and garbage-containing owners (§5.2).
It is **not** counted in the verified headline because it was not hunt-verified cluster by cluster,
and 10,509 B of it is owned by `linear_gap`-seeded functions whose own validity is suspect (§4).

Verified-tier arithmetic (exact, published base): `201,782 − 666 (BT false-positive code) +
18,586 (verified code in residual) = 219,702 B = 29.05%`.

Verified code in residual splits: new entry functions + veneer **7,028 B**, continuation blocks of
existing functions **11,558 B**. The largest single discoveries are the continuation blocks inside
the LZMA ARM core span and a 3.4 KB Thumb function at `0x1004D968` that sweep_gap seeded nothing for.

## 1. Root cause found: sweep_gap never follows conditional branches

Capstone reports conditional branches with mnemonics `beq/bne/bhi/blo/…` (verified:
`0x10040CBA: bne #0x10040CD2`, groups include `CS_GRP_JUMP`), and unconditional ones as `b`.
`sweep_gap.py` tests `m == "b"` (validate ~line 257, traverse ~line 385, linear-sweep wild-branch
check ~line 769), so:

1. **Cold blocks were missed.** Any block reachable only by a conditional branch was never
   absorbed into its owning function and was left as residual — the dominant cause of the
   largest residual gaps (§3). The linear sweep then also failed on them: after the owner's
   `pop {pc}` it started a fresh run at the cold block, hit the block's backward conditional
   loop (fallthrough in its model), and abandoned the run.
2. **BT false positives were easier to accept.** `validate()`'s wild-branch check only fired on
   mnemonic `b`, so data-as-code runs with wild conditional targets passed; several BT "functions"
   terminate in an incidental `pop {r0-r7,pc}` byte pattern (`bd f7`) that satisfied
   `require_return`.

A bug-compatible reconstruction (same `m=="b"` logic) of `functions.csv` reproduces the published
classification to within 2,860 code bytes (198,922 vs 201,782; standalone traversals stop at all
csv starts simultaneously, whereas sweep_gap traversed in seed order — §5.1). A *proper*
traversal (jump-group based, following conditional branches) of the same seeds reaches
315,247 code bytes and — significantly — **0 of the extra bytes fall inside any `known_data`
range** (islands A/B, font tables, task config), i.e. the recovered blocks are not wandering
into known data. This is the probable tier of §5.2.

## 2. BT-blob audit (deliverable 1)

### 2.1 Boundary verification — task upper bound is 0x800 too high

Payload per `firmware/hal/btif.h:40` and `btif.c` (`BT_PATCH_BASE 0x1007C9E6`, `BT_PATCH_LEN 0x7228`):
`0x1007C9E6 + 0x7228 = 0x10083C0E` (exclusive), **not** `0x1008440E` as in the task statement
(overstatement 2,048 B). Independent checks from `dump.bin`/carve:

- First bytes at `0x1007C9E6`: `FF FF FF FF E4 00 00 00 30 B0 02 00 74 A2 01 00 …` — matches the
  prior BT audit (first 4 data bytes zeroed on send; offset-like words `0x0002B030…` = BT-core
  addresses, not MAUI code).
- Last non-zero payload byte at `0x1008347E`; final 1,935 B are zero padding to the length.
- **End is proven by a pointer:** primary literal word `0x10083C0E` at `0x1002F1D4` is loaded by
  `ldr r0,[pc,#0x1C]` at `0x1002F1B4`; the getters at `0x1002F1B4–0x1002F1CC` load
  `0x10083C0E…0x10083C12` and `ldrb` each byte of the board-info string `"22222\0…"` that starts
  exactly there. The next struct therefore begins at the payload end.
- **Start is proven by a pointer:** alice2 translated image contains word `0x1007C9E6` at
  `0x102BEDE8`, loaded by three Thumb sites (`ldr r5,[pc,#0xB0]` @`0x102BED36`,
  `ldr r0,[pc,#0x64]` @`0x102BED80`, `ldr r2,[pc,#0x14]` @`0x102BEDD0`) — i.e. stock code treats
  it as a data base pointer for the patch download, not an entry point. No primary word points
  to it (stock caller lives in alice2/secmain side).

### 2.2 Every overlapping csv function: 17 inside payload + 1 in the overstatement zone

All 18 have `caller_count = 0`, sole seed `linear_gap`, and `entry_push_lr = False`.
`calls_to_known = 0` and `pools_plausible = 0` for every row. Full table: `bt_audit.csv`;
first-12-instruction disassembly per function: `bt_disasm.txt`. Summary:

| VA | Span | Mode | First insn | Garbage (sweep/proper) |
|---|---|---|---|---|
| 0x1007D0EF | 42 | thumb | `subs r6,#0xFC` | 0/1 (`stcl`) |
| 0x1007D43D | 34 | thumb | `lsls r2,r0,#0x11` | 0/0 |
| 0x1007D4E1 | 78 | thumb | `strh r1,[r1,#0x20]` | 2/6 (`cdp2`×…) |
| 0x1007D5D8 | 40 | arm | `streq sp,[r4,ip,asr #21]` | 1/1 (`cdphs`) |
| 0x1007E00C | 32 | arm | `strvc r0,[r0,…]` | 0/0 |
| 0x1007EF07 | 12 | thumb | `str r7,[sp,#0x3D0]` | 0/0 |
| 0x1007EF13 | 84 | thumb | `subs r4,#0xF1` | 2/2 (`ldc2` at +2) |
| 0x1007EF6B | 24 | thumb | `subs r2,#0xC` | 1/1 (`vshr.s64`) |
| 0x1007EF8F | 24 | thumb | `strh r6,[r0,#0x20]` | 0/0 |
| 0x1007EFB7 | 12 | thumb | `str r7,[sp,#0x3D0]` | 0/0 |
| 0x1007F33C | 24 | arm | `subseq r6,ip,…` | 0/0 |
| 0x1007FB73 | 16 | thumb | `str r4,[r6,r1]` | 0/0 |
| 0x1007FBCB | 30 | thumb | `strd sb,r5,[r3,#0xDC]!` | 0/0 |
| 0x100803C7 | 24 | thumb | `strh r5,[r7,#6]` | 0/0 |
| 0x1008044F | 80 | thumb | `ldr r1,[pc,#0x10]` | 0/1 (`cdp2`) |
| 0x10080AE1 | 56 | thumb | `add r6,sl` | 0/0 |
| 0x10080CAF | 38 | thumb | `mov r6,r4` | 0/0 |
| 0x10083FBC | 16 | arm | `strblo r3,[sb],#-0x401` | 0/0 |

Garbage = NEON/VFP/coprocessor mnemonics (`ldc2/stcl/cdp2/vshr.s64/vldmia…`) that cannot occur in
MT6261 MAUI code; present in the sweep-visited set of 4 rows and the proper-visited set of 6.
Typical Thumb samples (`bt_disasm.txt`): mid-stream entries (`subs/lsls/strh` first), wild stack
offsets (`str r7,[sp,#0x3D0]` with no frame), `ldr r4,[pc,#0x29C]` pools landing in payload data,
`svc #0xB`, `add pc,pc`, and terminators `pop {r0,r1,r2,r4,r5,r6,r7,pc}` with no matching push.
ARM samples are conditional-execute garbage (`streq/mvnsge pc/strlo pc/cdphs p2…`).

**Verdict (all 18): FALSE_POSITIVE / REMOVE (V).** Inside-payload rows are false by location
(a contiguous HCI patch download cannot contain interleaved MAUI functions) and by every
independent signal above. `0x10083FBC` is *outside* the corrected payload but inside the task's
overstated bound; it sits in blank/board-pin data after `0x10083C0E` and fails on the same
signals (conditional ARM garbage, no prologue, no caller). Code bytes removed:
650 B (inside payload) + 16 B = **666 B**. All 18 rows are in `functions_addendum.csv` as `REMOVE`.

### 2.3 Corrected boundaries (also `bt_boundaries.csv`)

| Range | Class | Evidence |
|---|---|---|
| 0x1007C508–0x1007C9E6 (1,246 B) | DATA_PTRTABLE_TAIL (V) | ROM2 pointer words `0x1036xxxx/0x102Exxxx`, date string `20150901144153a`, `ALPS`; primary pools point to 0x1007C508 |
| **0x1007C9E6–0x10083C0E (29,224 B)** | **BT_PATCH_PAYLOAD (V)** | §2.1 |
| 0x10083C0E–0x10083D04 (246 B) | BOARD_INFO_STRUCT (V) | `"22222\0"` + fields; proven base (§2.1). Note sweep `KNOWN_DATA` starts 6 B late at 0x10083C14 |
| 0x10083D04–0x10084396 | DATA_ZERO_PIN_TABLES (S) | sparse zero records; former `0x10083FBC` FP lives here |
| 0x10084396–0x1008467A (740 B) | DATA_TABLES (S) | rank-31 residual; symmetric 8 B records, power-of-two u16s, calibration-like u16 table (§3.4) |
| 0x1008467A–0x10084734 | FM_INIT_TABLE (known) | sweep `KNOWN_DATA` |
| 0x100847EF–0x10084BC0 | DATA_PTRTABLE (V) | hunt cluster §3.4 + tail to Island B |
| 0x10084BC0–0x100BA254 | ISLAND_B (known data) | sweep `KNOWN_DATA` |

Residual inside the payload (reconstructed mask): **26,503 B** of the 29,224 B payload is
published-residual; the rest is the 650 B FP "code", zero-fill tail, and small pool/string/ptrtab
bytes. The largest residual gaps in the whole image (`0x10080CD5` 5,667 B, `0x10082300` 4,386 B,
`0x1007E02C` 3,803 B, …) are all inside this payload.

## 3. True-code cluster hunt (deliverable 2)

Hunt set: the 20 largest non-BT `residual_unknown` gaps from `gaps.csv`
(`0x1004F840`+`0x1004FC34` merged as one 2,588 B cluster, 4 B pool at `0x1004FC30` between),
plus rank-31 `0x10084396` examined manually (it was dropped from the automated hunt by the
merge; see `cluster_summary.csv`). Total hunted: 27,171 B + 740 B. Per cluster: entropy
(whole + 256 B windows), zero/printable fractions, strict pointer plausibility, even-aligned
prologue scan (`push{…,lr}` Thumb / `stmfd{…,lr}` ARM), single-pass whole-image BL/B caller
scan and word-pointer scan (primary + secmain @0xF02684CC + alice2 @0x1024C800), proper
traversal of every seed with invalid/wild/bad-BL/garbage site recording (`gap_hunt.json`,
`gap_disasm.txt`). Caller attribution uses both sweep-owned instruction sets and csv span
ownership; both are recorded per hit.

### 3.1 New entry functions (CODE_NEW / CODE_VENEER)

| Entry | Arch | Code bytes (span) | Conf | Evidence (short; full in addendum) |
|---|---|---|---|---|
| 0x1004D968 | thumb | 3,400 (3,424) | V | `push{r0-r7,lr}` at boundary (prev func ends 0x1004D962); 1,685 instr, ret=2, invalid/wild/garbage/bad-BL all 0; BLs to known 0x10039B00/0x10037D18/0x100515FC; 3,002 B in gap + 398 B in adjacent residual to 0x1004E6C8. Cold blocks at 0x1004E1F0/0x1004E33C/0x1004E364/0x1004E474 are also B-targeted from 0x10035F6A/0x10048224/0x10048254/0x1004CA88 (shared tails; counted once) |
| 0x10050038 | thumb | 544 (544) | V | Sole even prologue in merged cluster; strict-clean 264 instr; BLs to known 0x100532F4/0x10053308/0x10039B48 |
| 0x10020B50 | thumb | 2,098 (2,136) | V | `push{…}` at boundary; strict-clean 1,030 instr, entire 906 B gap is its code + 1,192 B in adjacent residual, tail to known 0x100211D8 (whose span lies inside this span — visited set excludes its entry block; overlap caveat) |
| 0x1005FC94 | thumb | 762 (762) | V | `push{r0,r1,r2,r4-r7,lr}` after ARM veneer; strict-clean 371 instr |
| 0x1005FC8C | arm | 8 (veneer) | V | `add ip,pc,#1; bx ip` (`01c08fe2 1cff2fe1`) = interworking veneer to 0x1005FC94; Thumb decode of same bytes is garbage (`vrhadd` at +4) |
| 0x1001556C | thumb | 228 verified (1,112 span) | S | `push{r0-r7,lr}` at boundary; core 107 instr with BLs to known 0x1003415C/0x100169E8/0x10043678, ret=1; traversal pruned at embedded table 0x1001561E–0x1001562C (invalid `f4f32100`, bad-BL `bl #0xFA2D0F6` — table bytes decoded as code). Remaining ~828 B of cluster suspected same function |
| 0x10015BBC | thumb | 458 verified in cluster (874 span) | S | `push{r4-r7,lr}` + secmain word caller (`0x10015BBD @0xF02EAACC`); entry block dies at 6 B pool `0x10015BEA` (`feeafde3`, invalid Thumb-2); verified union of entry + seeds 0x10015BF0 (setter cold blocks) + 0x10015C68 (contiguous run 0x10015C24–0x10015DAA, ret at 0x10015F22) = 458 B; remainder suspected same function |

Why sweep_gap missed 0x1001556C/0x10015BBC: its `validate()` rejects any candidate with
`invalid>0` or a wild BL — exactly the embedded-pool blocks above — and its prologue scan
required the linear sweep's boundary test. The entries are nevertheless real (boundary prologue
at a gap edge + known-func BLs in the first block + word caller for 0x10015BBC); confidence S
reflects incomplete traversal, not doubt about the entry itself.

### 3.2 Continuation blocks of existing functions (CODE_CONT)

These are not new entries: the csv spans of the owning functions are understated because
sweep_gap stopped at their conditional branches. Each row below should be merged into the
owner's visited set (span extension noted).

| Gap (size) | Owner func | Incoming evidence | Verified code |
|---|---|---|---|
| 0x1006176C (2,408) | 0x1006145C LZMA core ARM | 423 distinct B targets / 523 hits from its span (e.g. sweep-owned `bhs@0x100615A8→0x1006176C`); `b@0x10061768→0x100620D4` jumps over it | 2,408 B — **all** gap bytes (602 ARM instrs, clean). Neighbouring ARM helpers 0x100610DC/0x10061268/0x100613DC spans overlap the same region and also branch in; per-block ownership among overlapping ARM entries is ambiguous, code-ness is not |
| 0x10060CF4 (788) | ARM helper cluster (0x100606E4/0x10060870/0x10060C34/0x10061268/0x100613DC/0x1006145C…) | B targets from 20 span owners in the ARM cluster before LZMA; Thumb decode invalid at +2 (`0x10060CF6`) confirms ARM | 780 B (8 B pools at end) |
| 0x10040CD0 (1,592) | 0x10040BEC (BL-seeded, 16 callers) | sweep-owned `bne@0x10040CBA→0x10040CD2` | 1,580 B, traversal ends 0x10041312 ret=1 (owner span grows 0x10040BEC–0x10041312) |
| 0x1004F840 (merged) | 0x1004F828 | span-owned `bne@0x1004F838→0x1004F840` | 1,974 B to 0x10050010 (then new func 0x10050038) |
| 0x1001F9A2 (1,036) | 0x1001F910 (BL-seeded) | sweep-owned `beq@0x1001F980`, `bge@0x1001F998` → gap start | 1,034 B, ends 0x10020196 |
| 0x10018FAE (898) | 0x10018F58 (csv code_bytes only 114 of 1,012 span) | 53 B sources from its span (sweep-owned `bne@0x10018FA6→0x10018FAE`, `blt@0x10018F70→0x1001905C`) | 898 B — all gap bytes |
| 0x100460B8 (792) | 0x10046030 | sweep-owned `beq@0x10046054→0x100460B8`, `beq@0x10046050→0x10046138` | 778 B |
| 0x1003F8D0 (774) | 0x1003F7E0 (BL-seeded) | sweep-owned `beq@0x1003F874→0x1003F8D0` (36 targets) | 774 B — all gap bytes |
| 0x10027321 (783) | 0x100272F4 dispatch (partial) | Entry `push{r1-r7,lr}@0x100272F4`; sweep span 16 B because `blo@0x100272FC` fell through to `pop{…pc}@0x10027302` in its model. Proper traversal reaches runs 0x10027322–27350, 0x100273EE, 0x1002741C, 0x100274E6, 0x10027580 (BLs to known)… | **104 B verified (S)** excl. garbage run 0x10027356–2736A (`cdp` at 0x1002735E is pool bytes). Remaining ~679 B are code-like dispatch/accessor blocks whose entry network was not reconstructed — counted as suspected code (§5), not verified |

### 3.3 Unresolved code-like cluster

**0x10016B6A–0x10016E76 (780 B, entropy 6.42, U).** No even prologue, no BL/B from any
span/sweep-owned instruction, no word-pointer into the cluster (primary/secmain/alice2 aligned
scan), and no csv function's proper traversal reaches it (tested the three preceding
`linear_gap` fragments 0x100169E8/0x10016A94/0x10016B46 — all return before it). Samples at
0x10016B6A (`cmp/beq/bl 0x10043F64`), 0x10016C80, 0x10016D80 are coherent Thumb with BLs to
known functions (0x1001824C, 0x10010F84, 0x10017874), so it is almost certainly code blocks of
an entry reached by a computed jump or a pointer form our scans miss — but no entry was
identified. **Not counted as verified code**; listed in the addendum as
`UNRESOLVED_CODELIKE/U` for follow-up (likely entry via the preceding fragment cluster at
0x100169E8 whose own boundaries are `linear_gap` artefacts).

### 3.4 Data clusters

All have entropy ≤4.91 (vs ≥5.39 for every code cluster above except the ARM pools tail),
zero fractions 25–64%, no valid even prologue/entry/continuation (every candidate traversal
dies invalid with no return), and structured records. Details in `cluster_summary.csv`.

| Gap (size) | Class (conf) | Structure evidence |
|---|---|---|
| 0x100BEA69 (2,963) | DATA_TABLE (V) | u32 record head; ROM2 ptrs `0x1035xxxx/0x1034xxxx` at +0x2C; `0x01` flag runs; at +1024/+2048 repeating 12 B `{id, 0xF038xxxx secmain ptr, 0}` records |
| 0x100BD99C (2,124) | DATA_TABLE (V) | charmap-like u8 head (~64 B), repeated MMIO word `0xA0010310`, bitmask u32s 1,2,4…128, `{0xF0058Cxx ptr, id}` records at +512, `{…,0x79xx}` records at +1024, secmain ptr table `0xF03CEFxx` |
| 0x100665DF (1,233) | DATA_TABLE (V) | MMIO/register descriptor records (`0xA07001xx` regs), u16 id/val table at +512, RAM-pointer table `0x14xxxxxx` at +1024, signed-offset table at 0x10066A5C, register-offset u32s at end. 17 word-pointer “entries” all invalid/no-return; the two B-hits to 0x10066708 are spurious ARM decodes of Thumb bytes in other spans |
| 0x100847EF (950) | DATA_PTRTABLE (V) | small-int records (head, misaligned gap start) then ROM2 pointer table `0x102E26xx` repeating; window entropies ≈1.3 after head |
| 0x100BFC00 (800) | DATA_PTRTABLE (V) | ROM2 func ptrs `0x102Axxxx` head, u16 index pairs at +0x28 (charmap-like subrange, ~36 B), secmain ptr records `0xF038D4xx`, primary/ROM2 ptrs (`0x1001E571`, `0x103B2A61`…) |
| 0x10084396 (740) | DATA_TABLE (S) | outside automated hunt: symmetric 8 B records (`2c71a8f1 d4f98e20…`), power-of-two u16s, calibration-like u16 table (~0x180–0x3DC), u16 ptr-ish table; entropy 5.63 is the only code-like metric, no prologue/entry found |

None of these is a font glyph blob in the main: the BD99C head and BFC00 index pairs are
charmap-like subranges (tens of bytes), the bulk is descriptor/pointer/MMIO tables. Font
residual is instead assessed in §5.3.

## 4. False positives beyond BT (spot-audit, no further removals)

Proper-traversal garbage (NEON/VFP/coprocessor mnemonics) by csv seed source:
`linear_gap 25`, `external_rom2 3`, `phase2_word_ptr 1`, `bl 1`; `svc` instructions:
`linear_gap 15`, `external_rom2 1`. I.e. essentially all semantically impossible instructions
in the published inventory sit in `linear_gap`-seeded functions — consistent with the BT
finding that linear-gap seeding is the FP source. That said, only the BT rows are removed
here: possibilities outside BT need per-function caller/prologue checks this audit did not
perform for all 659 `linear_gap` rows. Suspects flagged for follow-up (not removed, not in
addendum): `0x10031BE8` (`external_rom2`, span 3,120 B but code_bytes 14; proper traversal
contains `vrhadd.u16` at 0x10032AC4), `0x100659CC` (`linear_gap` ARM; `vldmdbhs`+`mrceq` at
entry+8/+36), `0x1000FB14`/`0x10030B04` (`external_rom2` entries decoding as coprocessor ops
at the entry address itself — possible mode/seed errors). The probable tier in §5.2 excludes
proper traversals of garbage-containing owners for this reason.

## 5. Coverage accounting and residual breakdown (deliverable 4)

### 5.1 Reconstruction basis (read this before the table)

Published counts are exact. My reconstructed byte masks (standalone traversals stopping at all
csv starts + sweep_gap's string/zero/ff/ptrtab heuristics) give: code 198,922 (−2,860 vs
published), pool 16,998 (−92), known_data 316,500 (+86), string-ish 6,370 (−26), zero 5,206
(exact), ff 192 (exact), ptrtab 5,016 (exact), **residual 207,158 (+2,986 vs published
204,172)**. The small deltas are seed-order/boundary effects of standalone traversal (1.4% of
code). The partition below is on the reconstructed residual (207,158 B); headline coverage
uses published base + exact deltas (666 B removed, 18,586 B verified), independent of the
reconstruction delta. `accounting.json` holds all machine-readable numbers.

### 5.2 Tiers

- **Verified (this audit):** code 201,782 − 666 + 18,586 = **219,702 B (29.05%)**.
  Verified residual bytes: entries 7,028 + continuations 11,558.
- **Probable:** proper-traversal delta of existing seeds ∩ residual, excl. BT payload and
  garbage owners, excl. verified overlap: **+104,977 B** → 324,679 B (**42.93%**).
  By owner seed: `bl` 53,150 · `prologue_scan` 18,444 · `linear_gap` 10,509 · `phase2_word_ptr`
  10,042 · `external_rom2` 6,192 · `manual_known` 4,042 · `phase2_pool_ptr` 2,130 · `bl_scan` 468.
  Excluding the `linear_gap`-owned part (least trustworthy owners): 314,170 B (41.54%).
  A re-run of sweep_gap with the conditional-branch fix should recover most of this tier
  mechanically; it is presented as an upper-bound estimate, not as verified inventory.

### 5.3 Residual partition (reconstructed basis, 207,158 B)

| Category | Bytes | % of recon. residual | Notes |
|---|---|---|---|
| code — verified in hunt | 18,586 | 8.97% | §3.1+§3.2 (entries 7,028 + conts 11,558) |
| code — probable rest | 104,977 | 50.68% | §5.2 (proper delta outside hunt/BT) |
| patch (BT payload) | 26,503 | 12.79% | §2; rest of payload is FP-code/zero/pool in published classes |
| data — hunt clusters | 8,810 | 4.25% | BEA69+BD99C+665DF+847EF+BFC00+84396 (§3.4) |
| data — pools/padding in code clusters | 146 | 0.07% | literal pools between blocks in CODE clusters |
| data — board/island-adjacent rest | 920 | 0.44% | residual in 0x10083C0E–0x10084BC0 outside BT/hunt (pin/zero/FM-adjacent tables) |
| font — candidate tail gaps | 3,705 | 1.79% | residual in the two gaps between known font tables: 0x100BB208–0x100BC487 (after ISO8859 subtables) and 0x100BC75C–0x100BD99C (after charmap). Type inferred by adjacency only (S/U); glyph decoding not attempted |
| unknown — suspected code | 2,721 | 1.31% | 16B6A 780 (§3.3) + 27321 remainder 679 (§3.2) + 1556C/15BBC remainders 1,262 (§3.1) |
| unknown — main region rest | 33,832 | 16.33% | residual outside hunt/BT that even proper traversal of csv seeds does not reach: small (<774 B) inter-function gaps, literal pools of the newly found functions, and blocks whose entries are in other residual gaps (cf. §3.3) |
| unknown — tail region rest | 6,958 | 3.36% | residual ≥0x100BA000 outside hunt/font ranges; plausibly further descriptor/font tables, not individually classified |
| **Total (recon)** | **207,158** | 100% | published residual 204,172 (+2,986 recon delta, §5.1) |

Five-category roll-up requested: **code 123,563** (59.65%, of which verified 18,586) ·
**patch 26,503** (12.79%) · **data 9,876** (4.77%) · **font 3,705** (1.79%, candidate) ·
**unknown 43,511** (21.00%, incl. 2,721 suspected code and 6,958 tail-region bytes that are
likely data/font but were not individually classified).

For reference, the published (pre-audit) residual of 204,172 B therefore decomposes
approximately as: ~18.6 KB verified code, ~105 KB probable code, ~26.5 KB BT patch,
~8.8 KB proven data tables, ~3.7 KB font-candidate, and ~41 KB still unknown
(recon-adjusted; ±3 KB reconstruction delta).

## 6. Limitations and recommended follow-ups

1. **Fix sweep_gap's conditional-branch handling and re-run.** Use Capstone jump groups (or
   mnemonic-prefix `b*` excluding `bl/blx/bx`) in `validate()`, `traverse()` and the linear
   sweep's wild-branch check. Expected recovery ≈ probable tier (§5.2). Then re-audit
   `linear_gap` seeds (659 rows) with the garbage/caller tests used here — BT suggests a
   long tail of smaller FPs in data blobs (cf. §4 suspects).
2. **Owners' spans in csv are understated** for every CODE_CONT row in §3.2 (e.g. 0x10040BEC
   truly ends 0x10041312; 0x10018F58 is ~898 B larger than its 114 code_bytes). Any consumer
   of `functions.csv` spans (transcription sizing, overlap checks) should apply
   `functions_addendum.csv` continuations. Overlapping ARM spans around LZMA
   (0x100606CC–0x100627xx) need a dedicated pass to assign per-block ownership.
3. **0x1001556C / 0x10015BBC traversals are incomplete** at embedded pools
   (0x1001561E–1562C, 0x10015BEA); their remaining blocks are suspected, not verified.
   A table-aware traversal (skip pool ranges referenced by `ldr [pc,…]`/jump tables) would
   close them. Entry VA/code_bytes for 0x10020B50 overlap known func 0x100211D8's span —
   resolve by re-traversal with 0x100211D8 as a hard stop in both directions if exact
   boundaries are needed.
4. **0x10016B6A cluster (780 B)** has no identified entry — try function-pointer/table
   searches in ROM2/secmain (not just aligned word equality) and backward slicing from its
   internal BLs. The preceding `linear_gap` fragments at 0x100169E8–0x10016B6A are likely
   pieces of the same function with wrong boundaries.
5. **Data-cluster semantics** (BEA69/BD99C/665DF/BFC00/84396) are structural identifications
   only; naming them (which LCD/BT/GPIO structures) needs xref tracing from their users,
   not done here. Font-candidate bytes (§5.3) likewise need glyph-layout validation before
   being labelled font.
6. Reconstruction drift (§5.1, +2,986 B residual) is disclosed wherever recon-basis numbers
   are used; verified/probable headline percentages use published-base arithmetic.

## Appendix — evidence map

- BT boundary + per-function disassembly: `bt_disasm.txt`, `bt_audit.csv`, `bt_audit.json`
- Corrected region boundaries: `bt_boundaries.csv`
- Cluster metrics/candidates/callers: `gap_hunt.json`, `gap_disasm.txt`, `cluster_summary.csv`
- Byte accounting: `accounting.json` (recon counts, partition, prob-by-seed, cont unions)
- Addendum (35 rows: 18 REMOVE, 6 CODE_NEW, 1 CODE_VENEER, 9 CODE_CONT, 1 UNRESOLVED):
  `functions_addendum.csv`
- Scripts: `analyze2.py` (sweep-exact + proper reconstructions, BT audit, single-pass
  branch/word caller scans, hunt), `finalize.py` (targeted traversals, masks, addendum).
  `analyze.py` is the superseded v1 (proper-owner circularity; kept for provenance).
