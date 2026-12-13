# GSM L2/L3 + SIM extraction — Lava A3 (MT6261) stock binaries

**Date:** 2026-12-13 · **Scope:** everything needed to implement the GSM
L2/L3 + SIM stack from stock binaries; closes gaps G2–G5 of
`docs/reports/GSM_RESEARCH.md` §6 as far as the bytes allow.
Confidence: **V** verified in disassembly (bytes shown) · **S** strong
evidence · **U** unknown.

## 0. Artifacts, method, corrections

| Artifact | VA mapping | SHA-256 |
|---|---|---|
| `secmain.bin` (1,470,428 B) | `VA = file_off + 0xF02684CC` (S) | `9d303042…a32` ✓ |
| `alice2_decomp_translated.bin` (1,571,040 B) | `VA = file_off + 0x1024C800` | `f236ca90…fcf` ✓ |
| `primary.bin` (756,268 B) | `VA = file_off + 0x1000A5B0` | (inventory copy) |
| `dump.bin` | flash offsets | `104b5670…589c7e` |

Method: Capstone 5.0.7 Thumb disassembly of every anchor, a byte-scan
BL/BLX-immediate caller census over all three images (~44k sec + ~66k
alice + ~14k pri candidates, decode validated against known sites),
ARM-veneer resolution (`ldr pc,[pc,#-4]` + target word; 3,077 sec
veneers, 2,143 alice veneers), task-descriptor resolution from the
primary task table, and pattern scoring of RX-parser idioms over
prologue-validated functions.

Byte evidence for the main anchors (first 8 bytes at VA):

```
0xF026B600 4d4910b54c68c188   RR FSM dispatcher
0xF0304ED4 ff211d314143144a   ctx-setter
0xF0269C54 7fb504000f221021   RR task loop (descriptor word0)
0xF030C86C feb504008f480025   LAPDm TX formatter
0xF02772D0 f0b5050008000024   LAPDm UI sender
0xF02CA7D0 70b52a4d0b78a869   SABM/DISC builder
0xF02D3B34 ffb5070087b00020   LAPDm TX primitive processor
0xF028F2E4 f7b50298c0696ff0   SIM reset/ATR
0xF027FEC0 ffb5d86915001e00   ATR print/convention
0xF02FDB38 70b50d001600069c   APDU builder
0xF02F53E0 10b502690549002a   SIM clockgate
0xF02ADB40 70b5012041f0a4fc   SIM DCL helper
0xF0269794 f0b5040087b07ff0   L1 task loop
0xF02699B8 f0b5040085b07ff0   L1_2 task loop
0xF02F3CBA f8b5f92006f005fc   L1SM ISR tail
0x1025A25C f8b50500ca880800   SIM dispatcher (ALICE_2)
0x10033B68 ffb507001e000024   kal_create_timer (primary)
```

**Corrections to prior docs (V):**

1. **`L2_rand_fill_bit` is not at `S+0x124`.** `S+0x124 = 0xF02685F0` is
   code bytes (`11681b0c…`), never referenced as a literal. The pad-mode
   byte is at **LAPDm-runtime-ctx +0x124**: UI sender `0xF0277338`
   computes `[[0xF00A84B8]+0x18] + 0xFF + 0x21 + 4` and reads it.
   `0xF026EED8` is an RR-FSM special-case action (msg `0x1739`, §2),
   not a pad-flag setter.
2. **Dispatch table `0xF0388150` is three contiguous tables**, not one
   LAPDm table (§1.3).
3. **SIM dispatcher has 48 case bodies, not 17** (§4.1): 2 direct
   `BLX` veneers + 46 case-block veneers, all distinct.
4. **EB660 linear-disassembly garble is inline table data.** Calls via
   veneer `0xF02EB660` → SRAM helper `0x70008BAC` (sec) /
   `0x10037CB8` (primary veneer to same helper) are followed by inline
   `u16` tables; the following halfwords are data, and execution resumes
   at table-selected continuation blocks. Any linear sweep must expect
   this. Helper internals are **U** (SRAM-resident, not in any decoded
   image; only its veneer pointers `0xF02EB664`/`0x10037CBC` are).

---

## 1. (a) LAPDm RX air-frame parser hunt

### 1.1 TX side re-verified (V) — the conventions RX must mirror

- **Formatter `0xF030C86C`** (sole direct caller: TX processor
  `0xF02D3DEC`): ctx = `[[0xF00A84B8]+0x18]`; zeroes ctx+0x11/0x12;
  total = `0x15` (21) if `[r4arg+1]==0x18` else `0x17` (23), buffer
  offset `ctx+0x13`/`ctx+0x11`; subctx = `[ctx]` if arg-byte+2==0 else
  `[ctx+4]`; addr octet at `0xF030C910`: `(SAPI<<2)|(CR<<1)|1` →
  `strb` to buffer; I-ctrl at `0xF030C946`: `Nr<<5 | P<<4 | (Ns-1&7)<<1`
  (P=1 path subtracts 1 from Ns before masking); RR ctrl `…|1`,
  REJ `…|9`; U-ctrl block at `0xF030C9A2`: SABM `0x3F`, DM
  `(P<<4)|0x0F`, DISC `0x43`, UA `0x63` (both `|P<<4` via unified tail).
- **UI sender `0xF02772D0`**: builds UI frame (ctrl 0x03 via formatter
  tail), pads to 21 B (SACCH, channel byte `0x18`) / 23 B with byte at
  ctx+0x124 selecting pad mode: `0` → `0x2B` fill (`memset` path
  `0xF027739A`, `r1=0x2B`), `0xFF` → `0x2B` fill as well (0xF027736E
  `cmp #0xFF` beq), other → random-byte loop via veneer `0xF02EB040`
  → ALICE `0x103271FC` (**S**: rand-byte helper) and range helper
  `0xF02EB038` → `0x1033CF44`. Results stored to ctx flags +0x1C..1E=0
  on success path.
- **SABM/DISC builder `0xF02CA7D0`** (sole caller `0xF02C5852`):
  validates primitive bytes `[r1]==3, [r1+1]==3, [r1+3]==6,
  [r1+4]==0x2D`; writes `[r1+5]&7` to `[r2]`; then if
  `[[glob+0x18]]+1 == 3` stores `0x3F` (SABM) else if `==4` stores
  `0x43` (DISC) at buffer+1 with len octet `1` at buffer and buffer+2;
  pads from offset 3 to `0x17` with `0x2B` (`0xF02CA842`, memset via
  `0xF02EB608`→primary `0x100443CC`) or random bytes (loop
  `0xF02CA830/85C` via `0xF02EB040`). Returns buffer ptr or 0.
- **TX primitive processor `0xF02D3B34`** (callers only the three
  EB660 wrappers `0xF02CB220/2A0/2F8`): works on LAPDm ctx
  `[[0xF00A84B8]+0x18]`, subctx `[ctx]`/`[ctx+4]`, flags ctx+0xC/D/E,
  subctx+9; calls formatter at `0xF02D3DEC`, then pad/random fill to
  `0x17` (loops at `0xF02D3E1C/3E46`), stores `1,3,1` to
  ctx+0x11/0x12/0x13 (`0xF02D3DFE`). Retransmit/N200 logic is in
  **`0xF030CAB4`** (called by B34 at `0xF02D3B48` with saved arg and at
  `0xF02D3B52` with `r0=3`): decrements byte at `subctx+(r1==0x18 ?
  0xA : 0xB)`, on expiry checks subctx+0x60+8 flag and ctx+0xC… —
  this is the T200/N200-counter delivery path that exists in stock
  (**V** for the counter mechanics, **U** for the mapping of its
  arguments to spec T200/N200 names).
- **State actions / send helper**: dispatch segment-2 entries
  (`0xF0276CD4`, `0xF0276E44`, `0xF02771C4`, `0xF0277088`, `0xF02770C0`,
  `0xF0276FF0`, `0xF02771FC`, plus UI `0xF02772D0`) build primitive
  structs and call send helper `0xF0302660` / `0xF0302C34` with
  dest = `0x2B+sel` / `0x31+sel`, sel from selector `0xF0305158`
  (0/1/4 → RR mods 43/44/47, 49/50/53) — re-verified at
  `0xF0276D16`, `0xF0276E9E`, `0xF0276F3E` (bytes `…3130 adds r0,#0x31`).

### 1.2 RX hunt — methods and result

Searched for a function that decodes wire octets
(addr `(b>>2)`, EA bit0, len `b>>2`, Nr `>>5&7`, Ns `>>1&7`, P `>>4&1`,
ctrl cmp `0x3F/0x63/0x43/0x03/0x0F`, Nr/Vr update) by five methods:

1. **RR FSM action scoring (V-negative):** all 92 distinct action VAs
   from the four FSM tables (§2) scored for RX idioms — none shows
   addr/len/ctrl decode; actions read L3 fields from ctx
   (`[ctx+0x28]`, `[ctx+0x1D]`, `[ctx+0x10]+0x20…`) and call ALICE
   veneers `0x1032xxxx`. The FSM consumes *primitives*, not wire bytes.
2. **Global prologue-validated scan (V-negative):** every BL-target
   function in sec+alice starting with `push`, scored for
   `ldrb [buf,#1]`→`lsrs #2`, `ldrb [buf,#0]`→bit0 test, `lsrs #5`,
   ctrl cmps. Only false positives: bitmap allocator `0xF0311230`
   (`>>5` = word index), ALICE field-getter `0x102A5D74` (switch on
   field IDs `{0,1,3,0xB,0xF,0x13,0x21,0x27,0x41,0x43,0x61…0x67}`
   reading ctx bytes — `0x63` there is a field ID, not UA), and
   `0xF036CBB8` (data-table hits).
3. **LAPDm cluster scan (V-negative):** `0xF02C0000–0xF02E0000`,
   `0xF0268000–0xF0280000`, `0xF0300000–0xF0310000` BL-entry functions
   scored the same way; the TX formatter itself is the top hit (23
   points, calibration) and no RX-shaped function follows it.
4. **Dispatch-table callees (V-negative):** segment-2 state actions
   (§1.3) are TX initiators (build primitive → send helper); segment-1
   (`0xF0356xxx`) is a trace/logging SAP (log macros via
   `0xF02EB5B8`, string-offset literals `0x1490xxxx`); segment-3
   (`0xF0287xxx`, used by dispatcher `0xF02DC9E4`, §2.3) is a second
   RR/L1 primitive dispatcher keyed on msg ranges `0xE75–0xEA0` /
   `0x1364–0x1381`, also primitive-field based.
5. **L1 loop handlers (S):** L1/L1_2 handlers (§3) pass *already-split
   fields* — `para[4]`, `ldrh para+6`, `para[8]`, `para[9]`,
   `ldrsb para+10`, `para[11]` — to callees `0xF026CE10/CE34/CE40`,
   `0xF026CF20/CF90/CEC0`. `0xF026CF20` itself tests its first arg
   against `0x9B` and calls into the `0xF02DBxxx` LAPDm-adjacent
   cluster; this is the closest thing to an RX entry on the ARM side
   (**S**), but it operates on decoded fields, not raw octets.

**Conclusion (a):** there is **no standalone LAPDm wire-octet RX
parser function in sec-main or ALICE_2** within the searched scopes
(**V-negative** for the five methods above; the one scope not
exhaustively scored is inside EB660 inline-table continuation blocks,
whose table format is U). Stock instead delivers field-decoded
primitives (DSP/L1-side split, consistent with §3) into the RR loop
(§2) and the TX processor (§1.1). For implementation: write the RX
parser per GSM 04.06 against the ctx conventions verified above
(subctx `[ctx]`/`[ctx+4]`, counter byte subctx+0xA/B via
`0xF030CAB4` mechanics, pad-mode byte ctx+0x124), and deliver
primitives with dest-mod `0x2B+sel`/`0x31+sel` as the send helper does.
T200 *delivery* (timer expiry → primitive to RR) is **U**: no timer
name or expiry handler for LAPDm was found by name/idiom search; the
counter function `0xF030CAB4` is the only T200-shaped body located.

### 1.3 Dispatch table `0xF0388150` — segmented (V)

181 `u32` entries to `0xF0388424`:

| Segment | Entries | Targets | User |
|---|---|---|---|
| 0–17 | 18 | `0xF0355FD…0xF0356A9D` trace-SAP cluster | ptr stored by `0xF0355BE4` into a struct (`[sp+0x28]` deref); generic SAP dispatch (U exact indexer) |
| 18–107 | 90 = 2×45 | LAPDm state actions, 9 groups×5 repeats per half (`6CD4,72D0,6E44,7218,71C4,7088,70C0,6FF0,71FC` + zero group) | LAPDm primitive dispatch (indexer U) |
| 108–180 | 73 | `0xF0286xxx–0xF0287xxx` + 1 ALICE | dispatcher `0xF02DC9E4` via base `0xF0388300` (`0xF02DCA48`: `[table−0x3A00+0x2C+msg*4]`) |

Only one literal reference to the table base exists
(`0xF0355D98`, in the storing function above) — V.

---

## 2. (b) RR FSM tables decoded

### 2.1 Dispatcher `0xF026B600` (V, bytes `4d4910b54c68c188…`)

```
ctx   = *(uint32*)0xF00A84B8 + 4          // [glob+4] array elem (ctx-setter)
msg   = *(uint16*)(ilm+6)
if (msg == 0x1BEB) {                       // literal @0xF026B73C
    if (fn_0xF02E9170() == 0x1D) fn_0xF02E98C8(ctx[0x34]);
    return;
}
if ((uint32)(msg + 0xFFFFF3E9) <= 3)       // 0xC17..0xC1A
    action = T2[msg][ctx[0x1D]];           // [[0xF0388824 + (msg<<5) + (state<<2) - 0x18300 + 0x20]]
else if ((uint32)(msg + 0xFFFFF3E9 - 0x65) <= 0x32)   // 0xC7C..0xCAE
    action = T3[msg][ctx[0x1D]];
else if ((uint32)(msg + 0xFFFFF3E9 + 0x65) <= 0x1F)   // 0xBB2..0xBD1
    action = T1[msg][ctx[0x1D]];
else if ((uint32)(msg + 0xFFFFF2A4) <= 1)  // 0xD5C..0xD5D
    action = T4[msg][ctx[0x1D]];
else if (msg == 0x12D5) action = 0xF02E6078;
else if (msg in {0x12D7, 0x491, 0x4D4, 0x4AF}) return;      // drop
else if (msg == 0x4DE) action = 0xF026EE70;
else if (msg == 0x4E0) action = 0xF026EEAC;   // 0x27<<5
else if (msg == 0x3D03) action = 0xF026ED24;
else if (msg == 0x3CFA) action = 0xF026EDC8;  // 0x3D03-9
else if (msg == 0x1739) action = 0xF026EED8;  // (no para reload: tail path at 0xF026B70A)
else if (msg == 0xA1D)  action = 0xF026EE1C;
else if (msg == 0xA1E)  action = 0xF026EE5C;
else fn_0xF02EB658(ilm);   // veneer -> primary error/log tail
// call: r0 = ilm+8 (local para), r1 = ilm+0xC (peer para); blx action
```

Verified arithmetic: each literal+adjustment reconstructs exactly the
named table base at its lowest msg (e.g. T2: `0xF0388824−0x18300+0x20+
(0xC17<<5) = 0xF0388824`). Entry = `u32` Thumb VA (`|1`), row stride
32 B = 8 states × 4 B. State byte is `ctx+0x1D` (no mask — state ≥8
would read into the next row; body must guarantee <8, **U**).

### 2.2 Tables (`rr_tables.csv`, 712 rows, V)

| Table | Base | Msg range | Rows×8 | Distinct actions | Mostly |
|---|---|---|---|---|---|
| T1 `S+0x11FF58` | `0xF0388424` | `0xBB2–0xBD1` (2994–3025) | 256 | 40 | ALICE `0x102677xx–0x102682xx`, 1× `0xF0287D68` |
| T2 `S+0x120358` | `0xF0388824` | `0xC17–0xC1A` (3095–3098) | 32 | 12 | ALICE `0x102662D0`/`0x10267B90`… |
| T3 `S+0x120758` | `0xF0388C24` | `0xC7C–0xCAE` (3196–3246) | 408 | 46 | ALICE `0x1025D6xx–0x10261xxx`, sec `0xF02750xx` |
| T4 `S+0x120DB8` | `0xF0389284` | `0xD5C–0xD5D` (3420–3421) | 16 | 1 | `0xF02783A0` everywhere |

Defaults (V): `0xF0278398` = `blx 0xF02EB658; pop` — unhandled-log
(388 cells); `0xF02783A0` = `bx lr` — no-op (80 cells);
`0xF02783B8` = `bx lr` — no-op (9 cells). T2→T3 gap
(`0xF03888A4–0xF0388C24`, 224 words) is all zero (V). No null entries
inside any table.

Interpretation (**S**): this is the RR (RLC) entity FSM: 8 states in
`ctx+0x1D`, four primitive families (118 msg IDs), actions split
between sec-main (`0xF0275xxx`, `0xF02AB960`) and ALICE_2
(`0x1025Dxxx/0x1026xxxx`). The ALICE actions operate on RR ctx fields
(`+0x28` cell/ARFCN-shaped `u16`, `+0x14`, `+0xD`, `+0x10` array) —
see e.g. `0x102662D0` (§1.2 method 1). Names of the 8 states are **U**
from bytes alone; OsmocomBB `RR_STATE_*` mapping is a transcription
task, not evidence.

### 2.3 RR loop, ctx-setter, second dispatcher (V)

- **Task loop** `0xF0269C54` (descriptor `0xF036E228` word0; init
  `0xF0269BF8` word1): recv ILM to stack; `dest-0x2B` → EB660 helper
  (instance select) → `ctx_setter(0/1)`; stores `msg_id` to
  `ctx[glob]+0x80+0x14`; calls FSM `0xF026B600(ilm)`; frees ILM unless
  `ilm+0 == 0x67`. Second recv path (task-table entry
  `[0xF006161C][byte*0x34+0x14]`, call 0xF0269CEC) → ctx-setter →
  `0xF026B314(ilm)`.
- **Ctx-setter `0xF0304ED4`** (arg = instance idx):
  ```
  glob[0]    = 0xF00A84D8 + idx*0x11C
  glob[4]    = 0xF00FFB4C + idx*0x170      // FSM ctx array
  glob[8]    = 0xF0147664 + idx*0x244
  glob[0x10] = 0xF014742C + idx*0x68
  glob[0x14] = 0xF014685C + idx*0x5E8
  glob[0x1C] = 0xF0147AEC + idx*0x3C0
  *(0xF00FFB28) = 0x3FB000 + idx*10
  ```
  (glob base `0xF00A84B8`; verified instruction-by-instruction.)
- **Init `0xF0269BF8`**: loops idx 0..1: ctx-setter, memset
  `[[glob]]+0x80` size `0x11C`, selector `0xF0305158`, calls
  `0xF026B298`/`0xF026B59C`, sets bytes `+0x83=6, +0x6D=1, +0xF5/+0xF7=0`.
- **Second dispatcher `0xF026B314` → `0xF02DC9E4`**: if
  `[[0xF00FFB28]+7]==2` and msg `0x2CE7` → `0xF02DC9E4(ilm)` then
  `0xF026E8EC`; else send-to-queue `0xF02E5CD8` (result 0 → bump
  counter byte at `[[0xF00FFB28]]+8`, free para via `0xF02E5C88`).
  `0xF02DC9E4` ranges: `msg−0xE75 ≤ 0x2C` and `msg−0x1364 ≤ 0x1D`,
  singles `0xE7F(+0x1E/+0xA/+0x1A/+0x1F)`, `0x137D`, `0x1380`,
  `0x1BEB→0xF02E60B8`, `0x2CE7→0xF0277DA8`; actions via segment-3
  table (§1.3) with `[entry+0x2C]`/`[entry+0x30]` offsets (**V** for
  ranges, **U** for entry semantics).
- RSVA loop `0xF0269D9C` (descriptor `0xF036E254`) exists beside RR;
  semantics **U** (not in scope beyond noting the pair).

---

## 3. (d) L1 / L1_2 loops and thresholds

Descriptors resolved from primary task table (stub pool → 20 B sec-main
struct, V): L1 stub `0xF02690F9` → desc `0xF036C838` →
loop **`0xF0269794`**, init `0xF0269780`; L1_2 stub `0xF0269105` →
desc `0xF036C84C` → loop **`0xF02699B8`**, init `0xF026978E`.

### 3.1 Loop structure (V)

Both loops: `kal_get_task…(0x49/0x4A)` register, clock-gate checks
`0xF02D1998` with `0x49,0x7D,0x33` (L1 only; failure → exit), memset
ctx, init calls (`0xF026A7AC, 0xF03013A8, 0xF026B234, 0xF026B158,
0xF0301394` L1; L1_2 subset), then recv loop on ILM at `sp+0xC` (L1) /
`sp+0` (L1_2): tag `dest` via `0x1003CC34`, dispatch (below), free
unless `ilm+0==0x67`. Default/unmatched → `0xF026A54C`: tail-call
`[[[0xF00984C0]+0x20 + (byte[ctx+1]<<2)]+0]` (`bx r1`) — a
runtime-registered handler table (**S**: registered by init code at
`0xF026B298` region; pointers are RAM, not in the image).

### 3.2 Threshold semantics (V)

The constants are **binary-search pivots**, not a handled-set:
`0x1363` and `0x3D11` are pivots; the handled IDs are the neighbours
found by the descent. Signed compares (`bgt`/`blt` after `cmp`) —
all IDs < 0x8000 so signed/unsigned agree here.

**L1 `0xF0269794`** (msg = `u16 [ilm+6]`):

| msg | Action |
|---|---|
| `0x135F` | `0xF026B244(ilm)` → para[4] → `0xF026CE10` |
| `0x1362` | `0xF026B250(ilm)` |
| `0x1363` | pivot; `==` → veneer `0xF02E5930` (log/status) |
| `0x1384` | `0xF02D9830()` (no ILM args) |
| `0x1739` | `0xF026A880(ilm); 0xF026A650(ilm); 0xF026A58C(ilm)` — three calls in fallthrough |
| `0x3D11` | `0xF026A908()` (clears `0xF00BF64C` bytes, calls `0xF026BB1C`) |
| `0x3D12` | `0xF026B136(ilm)` → para fields → `0xF026CF90` |
| `0x3D13` | `0xF026B120(ilm)` → para fields → `0xF026CF20` |
| `0x3D14` | `0xF026B108(ilm)` → para fields → `0xF026CEC0` |
| `0x45A8` | `0xF026B180(ilm)` (builds ILM src `0x49`, msg `0x45A9`) |
| `0x52F5` | peer-compare path: if `para+0x10 == ctx+0x10` → `0xF026A870`, set flag bits `0x30`; elif `== ctx+0x14` → log `0x30B`, `0xF026A868`, bits `0x30`; elif `== ctx+0x18` → `0xF02DAAAC`, `0xF026A878`, bits `0xC0` |
| other | `0xF026A54C` default tail-call |

**L1_2 `0xF02699B8`**: pivot `0x1384`; handled subset
`{0x135F→B244, 0x1362→B250, 0x1384→0xF02D9830, 0x1739→0xF026A8C4
(single-call variant of the 0x1739 group), 0x45A8→0xF026B1D4}`;
default `0xF026A54C`. (V)

Semantics (**S**): `0x3D11–0x3D14` are L1 measurement/BCCH-decode
notifications (handlers unpack `para[4]`, `ldrh+6`, `para[8..11]`,
signed bytes at +9/+10 — FB/SB/TA-shaped fields, names U);
`0x1739` is a shared "radio on/ready" notification fanned out to
three L1 sub-bodies in L1 and one in L1_2; `0x1384` is a no-arg
status/tick. `0x1363` itself only logs.

### 3.3 L1SM `0xF02F3CBA` (V, minor correction to prior)

Entry bytes `f8b5f92006f005fc`. Reads `u16 [0x83020500+0xC]`
(= `0x8302050C`) → `ctx[0xF0166FD8]+0x3C`; if
`byte[[0xF0057BB8]]==1 && byte[+1]&0x80` calls `0xF02FC7EC(0xC8,
status, byte[ctx])`; sets `ctx+6=1`; bit-tests status bits
`0x1E/0x17/0x16/0x1A/0x15` (via `lsls`+`bmi/bpl`) → decode tail at
`0xF02F3D14` region. No DPRAM reads (consistent with prior).

---

## 4. (c) SIM chain pseudocode

Common: SIM ctx array getter **`0xF02FE99C`**: `return 0xF0148BA8 +
idx*0x1C4;` (idx from `ctx+0x1C`, V). Dispatcher (**V**):
wrapper `0x102EE208(ilm)`: `inst = (ilm.dest − 21) & 0xFF;
SIM_dispatch(inst, ilm)` at **`0x1025A25C`**: `ctx = 0xF00FFE50 +
inst*0x3EC`; msg pivots `0x4BD/0x4A5/0x494/0x489` and EB660 tables
dispatch to 48 sec-main bodies (`sim_bodies.csv`, veneer-resolved).
Direct-known: `0x4BD→0xF0278A84`, `0x4A5→0xF027AD08`,
`0x494→0xF027AD10`, `0x489→0xF027A5E4`, `0x48E→0xF027AA5C`,
`0x490→0xF027B2EC`, `0x492→0xF027A790`, `0x454→0xF027ABA0`,
`0x487→0xF027B0F0`, `0x462→([ctx+0x20]+0x1C==2? 0xF027C7B0 : 0xF027AC10)`.
Remaining msgs go through EB660 inline tables (msg→body **U**, body
VAs V). SIM task loop itself is `0x1024EF70` (desc `0xF036E268`):
recv → `0x102EE208` → free unless sentinel; second phase at
`0x1024EFB6` re-dispatches by `msg*0x3EC` ctx math — same handler
family, details U.

### 4.1 Clockgate `0xF02F53E0` (V, 0x1C bytes incl. pool)

```c
void sim_clockgate(simctx *c) {          // r0
    *(volatile u32*)0xA0010324 = (c->f10 == 0) ? 0x10 : 0x20;  // CTL1 CLR bits 4/5
    fn_0x10042046((u8)c->f52);           // veneer 0xF02EA4C0; c+0x40+0x12
}
```

### 4.2 Reset/ATR receive `0xF028F2E4` (V; arg0 in saved r0 → `[sp+8]` after push)

```c
int sim_reset_atr(simctx *c) {
    simhw *h = ctx_get(c->f1C);                 // 0xF02FE99C
    sim_clockgate(c);
    u8 *p = h - 0xBF;                           // +0xFF+0x41 idiom
    if (p[5]==1 && p[0xB]==1 && h->fB==1) {
        if (h->f7 == 8) { wait_fn(0, c); h->f7 = 4; }
        else if (h->f7 == 9) {
            *(u16*)(*(u32*)(c+4)) &= ~2;        // SIM SRST/status reg
            u16 v = *(u16*)(h + 0x195);         // r0=0xFF+0x95 index
            wait_fn(v, c);                      // 0xF02FA8D4
            *(u16*)(*(u32*)(c+4) + 0x10) = 8;
            fn_0xF02F594C(h);
        }
    }
    fn_0xF029D720(c);
    h = ctx_get(c->f1C); p = h - 0xBF;
    u8 mode = p[2];
    if (!((mode==1) || (mode==2 && saved_r0_f==2) || (mode==3 && saved_r0_f==4)))
        return -1;
    *(u16*)(*(u32*)(c+4) + 0x10) = 0;
    byte_fn(h + 0x160 + 8 /*[r7+8]*/);          // 0xF02EA678
    fn_0xF02F0710(0, c);
    for (retry = 0; ; retry++) {
        wait_fn(10000 /*0x2710*/, c);           // ETU-scale delay (S)
        r = fn_0xF02A4B4C(saved_r0, c);         // ATR byte exchange (S)
        if (r == 0) break;
        if (fn_0xF02A4754(c) != 0) { /* fallthrough */ }
        if (p[0xB]==1) goto fail4;
        if (h->f7==1) h->f7 = 0; else return -1;
        if (retry+1 >= 3) break;                // 3 attempts (loop at 0xF028F3E4)
    }
    if (retry >= 3) return -4;
    *(u8*)(saved_r0) = h->f4;
    fn_0xF02A4970(c);
    if (h->fB == 1 && fn_0xF02A4C50(0xC1, 0xFE, c) == 0) {
        if (h->f7 == 0xA) return -0xB;
        p[0x11] = 0xFE;
    }
    h->f7 = 4; p[0x13] = 0;
    return 0;
}
```

Field names are offsets, not symbols (**U** for semantics beyond
f7=state, fB=present/enabled-shaped, f4=length-shaped — 0xF028F20
`strb r0,[r4,#7]` state writes 4/8 support this reading, S).

### 4.3 Convention / ATR print `0xF027FEC0` (V main path; args r2=mode, r3=ctx→r6)

```c
int sim_atr_print(simctx *c /*r3*/, int mode /*r2*/, ...) {
    h = ctx_get(c->f1C); 
    if (h->f38) fn_0xF02E9A48(h->f38);
    if (mode != 0) goto warm_path;              // 0xF0280010
    r = sim_reset_atr(stack_arg1, stack_arg0, c);
    h->f38 = fn_0xF02E9A48(...);
    if (r < 0) {
        log_0xF02FBFBC(0xA, r, 0, 0, c->f1C, 0);
        fn_0xF02D5C24(c);
        if (r == -1) (h-0xBF)[9] = 0;
        return r;
    }
    // build ATR dump string in 0xF01492B8:
    dst = 0xF01492B8;
    print(dst, fmt@+0x170); len = h->f10;      // [h+0x10] byte count
    for (i = 0; i < len; i++) print(dst, fmt_i, h->fC[i]);   // [r4+0xC+i]
    print(dst, fmt2, (h-0xBF)[6], 0);
    log_0xF02FBFBC(0xFD<<2, h->f4, h->fB, h->fA, ...);
    // convention detect:
    u16 sr = *(u16*)(*(u32*)(c+4) + 0x60 + 0x10);   // SIM status reg copy
    if (sr & 0x80)  print(dst, fmt_inv,  h->fC);    // bit7 path 0xF027FF9A (S: inverse)
    else if (sr & 0x8000... ) print(dst, fmt_dir, h->fC); // 0xF027FFA0 (S: direct)
    // exact bit mapping: two ldrh reads of same reg, sign tests at FF96/FFA4 — see notes
    if (h->fB == 0) {
        buf = fn_0xF02FE0A0(c->f1C);
        buf[0x46] = h->f168;                     // byte at h+0x168
        fn_0xF028F0E8(c);
        return (h->f4 == 4) ? 0 : 1;             // TS byte 0x3B vs 0x03 shaped (S)
    }
    ...
warm_path: // mode!=0
    if (h->fA == 1) { (h-0xBF)[0xB] = 1; ... }   // continues past 0xF0280010
}
```

The two sign-test branches are verified; which is direct vs inverse
is **S** (bit7 of the status copy). ATR format strings live at
`adr` targets inside the function (`+0x120/+0x13C/+0x170` from
`0xF027FEC0`); transcription should dump them from sec-main bytes.

### 4.4 APDU builders `0xF02FDB38` / `0xF02FDB5A` (V)

```c
// 0xF02FDB38: r0=CLA r1=INS r2=P1 r3=P2, stack: arg5=P3len arg6=data arg7=out
void apdu_build_case12(u8 cla,u8 ins,u8 p1,u8 p2,u8 p3,u8*data,u8*out){
    out[0]=cla; out[1]=ins; out[2]=p1; out[3]=p2; out[4]=p3;
    if (data) memcpy_veneer(out+5, data, p3);   // 0xF02EB628 -> 0x100440B0
}
// 0xF02FDB5A: extended: r5=Le-word ptr (stack), returns total length
u16 apdu_build_ext(...){
    out[0..3] = cla,ins,p1,p2; len=4;
    if (!p3 && !le_ptr) { out[4]=0; return 5; }
    if (p3==0 && le_ptr) { out[4]=*le_ptr; return 5; }
    out[4]=p3; len=5+p3;
    if (data) memcpy(out+5,data,p3);
    if (le_ptr) { out[len]=*le_ptr; len++; }
    return len & 0xFFFF;
}
```

CLA `0xA0` vs other is caller-side (verified: `0xF028B56A movs
r0,#0xA0` before `0xF02FDB38`; extended path at `0xF028B556` passes
INS `0x24`). Gate **`0xF02FE8BA`**: `return (ctx->f13==1 ||
ctx->f13==4) ? 0 : 1;` — caller `0xF028B5AE` returns `0xA03` when
gate==0 is false… precisely: `if (gate()==0) return 0xA03;` (V;
`0xF028B5AE ldr r0,[pc]=0xA03`).

### 4.5 DCL helper `0xF02ADB40` (V main path, 0x2E bytes + pool)

```c
void sim_dcl_helper(void) {
    idx = fn_0xF02EF490(1);                       // device index (S: SIM1)
    dev = (*(uint32**)(0xF010062C + idx*4));      // 84B DCL struct ptr
    h = dev->f1C_ctx;                              // [dev+0x1C]
    fn_0xF02FE99C(h);
    u8 v = *(s8*)(h + 8);                          // signed byte
    v2 = *(u16*)(*(u32*)(dev+4) + 0x14);           // [r1+0x14]
    fn_0xF02F5F82(6, 1, v2, v);
    fn_0xF02B61E8(dev, v2);
}
```

Neighbouring bodies at `0xF02ADB76/9A/BE` are the same shape with
different tail calls (voltage/clock setters, `cmp #0x94/#0x95…`
mode codes — register-code table, **S**). The 47-entry `SIM_DCL`
table and 84 B struct layout are DCMG-C data (prior, not re-verified
here — **S**).

---

## 5. (e) Timers + dispatch filters verified

### 5.1 Timers (`timers.csv`, V)

`kal_create_timer` **primary `0x10033B68`** (bytes `ffb507001e000024…`):
args `(name=r0, id=r1, arg2=r2=0, inst=r3)`; callee validates
`inst ≤ 0xFF` (error `0xC07`), allocs queue node (12 B) + timer
control (28 B, magic `0x545645`&#8230; stored at +0x10). All direct
call sites in the three images (BL census): 15 ALICE + 1 primary;
**no sec-main direct or veneer sites** (veneer map checked, V).
GSM-relevant rows (full table in CSV):

| Site | Name | r1 (id) | r3 |
|---|---|---|---|
| `0x102503F0` | `cc_base_timer` | `byte[ctx]+15` | 0 |
| `0x10250530` | `CISS_BASE_TIMER` | `ldrh[ctx]` (17/18 dest form) | 0 |
| `0x10250A30` | `L4CTIMER` | `ldrh[ctx]` (25/26 dest form, S) | 0 |
| `0x10250F26` | `MM_ACCURATE_TIMER` | `byte[ctx+0x44]+13` | 0 |
| `0x10250F3E` | `MM_INACCURATE_TIMER` | `byte[ctx+0x44]+13` | 0xFF |
| `0x10251350` | `RAC_Base_Timer` | `byte[ctx]+32` | 0xFF |
| `0x1025161C` | `SIM_BASE_TIMER1` | `r7` runtime (21/22 prior, U here) | 0 |
| `0x1025164E` | `SMS_BASE_TIMER` | `ldrh[0xF010063C]` | 0 |
| `0x1025A57C` | `SMSAL_BASE_TIMER` | `ldrh[0xF010A778]` | 0 |
| `0x102665D8` | `RRM_BASE_TIMER` | `selector()+43` | 0 |

Non-GSM context rows (same census): `BT_Timer` 202, `FMR Base Timer`
75, `GDD Base Timer` 161, `MED base timer` 192, `csmcc_base_timer`
(byte+37, sec string `0xF036F844`), primary `BMT Timer` 79/r3=0xFF.
`CAL Timer` (string `0x1024DE0C`) has **no** direct
`kal_create_timer` site — created by another path (**U**, noted for
completeness; not GSM L3).

### 5.2 ALICE_2 dispatcher filters (all V unless noted)

Loop shape (shared, V): descriptor word0 loop in ALICE
(`0x1024Exxx/0x1024F124/0x1024EF70`): `recv(sp)` → tag dest via
`0x1003CC34` → module dispatcher(ilm) → free unless `ilm+0==0x67`.

| Module | Dispatcher | Filter evidence |
|---|---|---|
| CC | `0x10250410` | Exact cmp chain: `0x343, 0x342, 0x33F, 0x344, 0x32A, 0x3CFA` → `0x10314580`; `0x1BEB` → `0x10256068`; plus flag-bypass `[0xF00B7EC8]+1==0` → first handler. **Set verified V.** |
| MM | `0x10250C98` | dest−13 ∈{0,1} else exit path; msg pivot `0x2EE`, base `msg−0xFFFFFD41` = `0x2BF` via EB660; above-pivot singles at `0x2EE+0x19=0x307` and nested ranges (`r3=0x1A1` → `0x48F`…) — core `0x2BF–0x2EE` **V**, upper singles exist (**S**; prior "48 ids" = core only). |
| CISS | `0x10250558` | dest−0x11 ∈{0,1}; pivot `0x38E`: below via EB660 base `0x389`, `+1→0x102568F4`, `+2→0x102564EC`, `+3→0x1025699C`, `+4→0x1025643C`, `==0x38E→0x102568AC`. Range `0x389–0x392` **V** (+one far single `0x1CEA` → `0x10256A18`, S). |
| RATCM | `0x1025137C` | dest−8 → instance check `0x102FBA30`; msg base `msg+0xFFFFE268` = `0x1D98` via EB660. Base **V**; upper bound `0x1DE0` **S** (EB660 table format U). |
| SMS | `0x10251698` | `msg−0x3EE < 0xE` → `0x1025A4AC`; `0x3FC–0x405` → `0x1025A4F8`; `0x1BEB` → `0x1025A4E4`. Range `0x3EE–0x405` + `0x1BEB` **V**. |
| SIM | `0x1025A25C` via `0x102EE208` | dest−21 instance; msg pivots §4. **V** (bodies), EB660 msg map **U**. |

Note the recurring `0x1BEB` in CC, SMS, RR-FSM (`0xF026B600` first
check) and second dispatcher — a cross-module "abort/reset-shaped"
primitive (**S**); semantics U.

---

## 6. What remains U (honest list)

- EB660/SRAM helper `0x70008BAC` internals and inline-table format →
  msg→body maps for MM-above-pivot, RATCM upper bound, SIM EB660
  cases, LAPDm segment-2 indexing.
- LAPDm RX: no wire parser exists on ARM side per §1.2 scoped
  proof-of-absence; T200 expiry→RR delivery path U. Implement RX
  per 04.06 into the verified ctx conventions.
- RR state names for the 8 FSM states; L1 para field names at
  `0x3D12–14`; SIM status-bit→voltage/convention mapping; SIM timer
  r1 runtime value at `0x1025161C`.
- `0xF026B314`/`0xF02DC9E4` segment-3 entry semantics; A54C
  registered-handler table contents (RAM-initialised).

CSVs: `rr_tables.csv` (712 rows), `sim_bodies.csv` (57 rows: 48
dispatcher bodies + 9 anchors/helpers), `timers.csv` (16 rows).
Scripts and raw disassembly extracts used for this report are under
`/tmp/opencode/re2/gsm/work/`.
