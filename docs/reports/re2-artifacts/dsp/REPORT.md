# DSP patch loading mechanism & Island-B residual — findings

**Scope:** Island-A loader `0x1005B8A0` transcription; search for DZ09 `DDL_*`
dynamic-load usage in primary/secmain/alice2; identification of the 34,611 B
residual at flash `0xB1B20–0xBA253`.
**Outputs:** this file, `loader_disasm.txt`, `ddl_sites.csv`,
`residual_attempts.log`, `residual_decoded.bin`, `residual_decoded/subNN.bin`,
scripts in this directory. Repo untouched (read-only); all writes here.
**Confidence:** V = verified in disassembly/bytes this pass · S = strong
inference · U = unknown.

Hashes re-verified: `dump.bin` `104b5670…589c7e`; residual raw
`61abbf4a8910ee803423a45d087a6340b21a25714ac1b2cd9fb89f2e0788cbe0` (34,611 B);
secmain `9d303042…a32`; alice2 translated `f236ca90…04fcf`.

---

## 0. Executive summary

1. **Island-A loader (`0x1005B8A0`) is the stock DSP-table loader**, called
   from exactly five sites (2× alice2 direct BL, 3× secmain BLX via veneer
   `0xF02EAFB8`) with selectors **0, 5, 25, 6001** observed (V). It expands
   Island-A chunks C01–C15 (BE24→LE32, BE16→LE16) into DSP RAM banks
   `0x82040000` / `0x82130000` / `0x82260000`, bracketed by a two-phase
   handshake on DPRAM `0x82207E76` (MCU status), `0x82207E78` (DSP status),
   `0x82207CF4` (`DP2_DDL_MCU_DSP_HAND_SHAKE == 0x8888`), and modem MMIO
   `0x83030008` (0 = loading, 1 = done). Register-level transcription §2.
2. **The DZ09 `DDL_*` trio at `0x82207E86/88/8A`
   (`DDL_TASK_FLAG`/`DDL_CHECK_POSITION`/`DDL_TASK_ID`) is not referenced
   anywhere in primary, secmain, or alice2** — no literal (LE/BE,
   aligned/unaligned), no `base+offset` computed access in a forward
   dataflow scan over every DPRAM-control pool, no word-index
   (`0x3F43/44/45`) immediate in a DPRAM context (§3, `ddl_sites.csv`).
   The dynamic-load handshake this build actually uses is the
   `7E76/7E78 + 7CF4 + 83030008` quartet above. The trio's semantics in
   this build: **unused (V-negative within the stated searches; U for
   exotic RAM-pointer-indirect forms, see §3.4)**. DZ09's own tree also
   never uses the trio (header only).
3. **The Island-B residual is SOLVED (V): it is not one blob, not DSP
   microcode, not encrypted, and not preset-dict LZMA.** It is **16
   concatenated raw LZMA1 streams**, each with a 5-byte header
   `{props=0x5D, dict_size=0x00010000 LE}` followed by a raw payload
   (first byte `0x00`), no end marker, size-terminated. Secmain resource
   descriptors at `0xF0380CCC…0xF03839F4` give each sub-stream's packed
   size (exact match to stream spans) and unpacked size (liblzma output
   is table size or table+1/+2 flush bytes). All 16 decode with stock
   liblzma (`lc=3,lp=0,pb=2`, dict 64 KiB, no preset dict) →
   **46,826 B total decoded**, sha256
   `5115c3d0ff2abc6c36aa71f7b9c4efb0a8dd71e36b99480687d63aaee8cf0e23`
   (`residual_decoded.bin`). MTK's own segmented decoder emulated on
   sub-stream 1 byte-matches liblzma (status 4, consumed exactly).
   Preset-dict independence is proven (zeros vs Island-B-concat presets
   give identical outputs on all 16). Content is binary resource tables
   (semantics U, §4.5) sitting in the same secmain descriptor series as
   Island-B chunks 44–60 — i.e. **MMI font/resource assets, not a DSP
   patch**. Prior attempts failed because they decoded at offset 0
   including the 5-byte headers (first byte `0x5D` kills the LZMA range
   init) and looked for 13-byte FORMAT_ALONE headers.
4. **GSM gap G1 verdict:** the residual-as-DSP-patch hypothesis is
   **refuted**. The only ARM→DSP code/table loading mechanism evidenced
   in this build is the Island-A loader (audio/MP3-flavoured callers,
   BE coefficient/table expansions). No GSM L1 DSP patch blob exists in
   flash corpora searched; if L1 DSP code is patch-loaded at runtime,
   it is not via the DZ09 `DDL_*` trio in this build (U — possibly
   ROM-resident base only, consistent with prior §3.5/§8 findings).

---

## 1. Address/field cheat sheet

DPRAM base `0x82200000` (`DPRAM_CPU_BASE`, DZ09 `mt6261.h:59`);
`DPRAM_BASE(w) = 0x82200000 + 2*w` (DZ09 `dpram.h:24`), so a byte offset
`0x7E86` is word `0x3F43`.

| Byte addr | DZ09 name | Used in stock? |
|---|---|---|
| `0x82207E76` | `DYNAMIC_DOWNLOAD_MCU_STATUS` | **Yes** — loader start/end (§2) |
| `0x82207E78` | `DYNAMIC_DOWNLOAD_STATUS` | **Yes** — loader pre-poll bit15 |
| `0x82207E86` | `DDL_TASK_FLAG` / `DP2_DYNAMIC_LOAD_FIELD` | **No hit** (§3) |
| `0x82207E88` | `DDL_CHECK_POSITION` | **No hit** |
| `0x82207E8A` | `DDL_TASK_ID` | **No hit** |
| `0x82207CF4` | `DP2_DDL_MCU_DSP_HAND_SHAKE` | **Yes** — `==0x8888` poll ×2 |
| `0x83030008` | (modem MMIO +8) | **Yes** — 0 during load, 1 after |
| `0x82207410` | `DP_SLOW_IDLE_DIVIDER` | Yes — `0xFFFF`/`0x000B` by pre/post helpers |

---

## 2. (a) Island-A loader `0x1005B8A0` — register-level transcription (V)

Full annotated disassembly: `loader_disasm.txt` (loader, sel1, sel2,
selector helper, three expanders, LZMA wrapper cluster, pre/post helpers,
all five callers, entry veneers). Function span `0x1005B8A0–0x1005B9F4`
(340 B, Thumb). Entry `r0` = selector → saved in `r5` (`movs r5,r0`
@`0x1005B8A2`); `sp -= 0x24` (two 12-byte descriptor structs at
`sp+0x14` and `sp+4`, plus scratch).

### 2.1 Entry veneers (all results discarded except side effects)

| Insn | Veneer | Secmain target | Behaviour |
|---|---|---|---|
| `0x1005B8A6` | `blx 0x10037C08` | `0xF0307D00` | Wait loop: spins (calling `0xF02EB650(1)`) until `[0xF008E6B0+0x34]==[+0x38]` (S: queue/system idle gate) |
| `0x1005B8AA` | `blx 0x10037A10` | `0xF02CF9C4` | `bx lr` — no-op stub |
| `0x1005B8AE` | `blx 0x10037A68` | `0xF03069DC` | Returns `([0xF008E4B0+4]&0x1134)!=0`; loader discards r0 |

### 2.2 Pre-load handshake

```
r6 = 0x82207E60                      ; pool @0x1005B9F4
r4 = 0                               ; u16 timeout counter
loop @0x1005B8B6:
  r0 = u16[0x82207E78]               ; DYNAMIC_DOWNLOAD_STATUS
  if bit15(r0)==0: goto READY        ; lsls r0,#16 / bpl
  if r4 < 10: sleep(1) via 0x100336CC(1); r4 = (u16)(r4+1); goto loop
  u16[0x82207E78] = r0 & 0x7FFF      ; timeout: clear bit15 (lsl/lsr #17)
READY @0x1005B8C8:
  bl 0x10028D88                      ; pre-helper (below)
  u16[0x82207E76] = (1<<r5) | 0x8000 ; DYNAMIC_DOWNLOAD_MCU_STATUS = sel-bit + busy
  u16[0x83030008] = 0
  r4 = 1<<17 (0x20000 signed countdown); r7 = 0x82207CE0; r6 = 0x8888
wait1 @0x1005B904:
  if u16[0x82207CF4] == 0x8888: goto LOADED   ; DP2_DDL_MCU_DSP_HAND_SHAKE
  r0=r4; r4--; if r0>0 (signed): goto wait1
  bl 0x10043F64                      ; timeout handler (U: assert-like; poll resumes)
  goto wait1
LOADED: u16[0x82207CF4] = 0; r4 = 0   ; @0x1005B90A-0C
```

Pre-helper `0x10028D88`: `blx 0x1000B068` (lock veneer);
`byte[0xF00614C4+0x15]++` (signed-char refcount, returned in r0);
`u16[0x82207410] = 0xFFFF` (`mvns`); unlock `0x1000B060`. Post-helper
`0x10028DB4` is the mirror (decrement; on reaching 0 calls veneer
`0x10037A80`→secmain `0xF030A3A4` which writes `0x000B` to `0x82207410`).
Note: pre/post are generic (also called by primary dispatcher
`0x10013774`), not loader-specific (V).

### 2.3 Dispatch (sel1/sel2, type-3/4/6)

Descriptor struct filled by selectors (12 B + flag byte at +12):
`{u32 A, u32 buf_or_start, u32 len, u8 decoded_flag}` — see §2.5.
Expander call shape (sel1/type-4 example @`0x1005B91A`):
`r0=type; r1=A&0xFFFF` (`ldr [sp+0x14]` then `lsls/lsrs #16`);
`r2=len` (`ldr [sp+0x1C]`); `r3=src` (`ldr [sp+0x18]`); `bl expander`;
then `bl 0x10035424(desc)` (free).

Order in loader (all V):

```
if sel == 30: goto SEL2                                   ; @0x1005B90E
sel1(0xFF);  type4(desc); free(desc)                      ; C03 stored always
sel1(0x18);  type4(desc); free(desc)                      ; C02 stored always
if sel==0x18 or sel==0: goto SEL2                         ; @0x1005B94E/952
sel1(sel);   type4(desc); free(desc)
if sel != 5: goto SEL2                                    ; @0x1005B974
case5: selhelper(out=sp+4, r1=0, r2=0x10079424)           ; &C09 trailer[3]
       type6(A=[sp+4]&FFFF, len=[sp+0xC]&FFFF, src=[sp+8]); free(sp+4)  ; r0=6
SEL2 @0x1005B99C:
if sel2(sel, sp+0x14) != 0: type3(desc)                   ; r0=3
free(desc)                                                ; unconditional (flag byte was cleared by prior frees when sel2 finds nothing)
```

Selector tables (pools verified in `loader_disasm.txt`):

**sel1 `0x10030780(id=r0, out=r1)`** — sets `r1=0,r2=0` initially;
LZMA branches load `r2=&trailer[3]`, stored branches load
`r1=stored_trailer`; all converge on `bl 0x100465CC(out, r1, r2)`.

| id | branch | pointer | chunk |
|---|---|---|---|
| 5 | `0x100307CE` | `r2=0x10069794` | C01 LZMA type4 |
| 7 | `0x100307C2` | `r2=0x1006E620` | C05 LZMA type4 |
| 24 (`0x18`) | `0x100307BE` | `r1=0x1006AB74` | C02 **stored** type4 |
| 25 (`0x19`) | `0x100307A0` | `r2=0x1006ADEC` | C04 LZMA type4 |
| 255 (`0xFF`) | `0x100307BA` | `r1=0x1006AC50` | C03 **stored** type4 |
| 6001 (`0x1771`) | `>0xFF`, diff0 | `r2=0x10072AE8` | C06 LZMA type4 |
| 6002 | diff1 | `r2=0x10077184` | C07 LZMA type4 |
| 6003 | diff2 | `r2=0x10078FFC` | C08 LZMA type4 |
| other | fallthrough | `r2=0,r1=0` | helper LZMA path on NULL — unreachable from loader's guarded calls (U: would fault) |

**sel2 `0x100307F8(id=r0, out=r1)`** — returns `r4=1` if found else 0
(`0x1003083E`); constant `6001` from pool `0x10030844`.

| id | pointer | chunk (type3) |
|---|---|---|
| 5 | `r2=0x1007A14C` | C10 |
| 7 | `r2=0x1007AC40` | C11 |
| 30 (`0x1E`) | `r2=0x1007C4FC` | C15 |
| 6001 | `r2=0x1007B590` | C12 |
| 6002 | `r2=0x1007BE78` | C13 |
| 6003 | `r2=0x1007C498` | C14 |

**Expanders** (all take `r0=type, r1=A, r2=len_bytes, r3=src`):

- type4 `0x10044E84`: `dest = 0x82000000 + (type<<16) + (A<<2)`
  (`0x41<<25` materialises `0x82000000`); loop while `len>=3`:
  `u32 = BE24(src[0..2])`, `stm dest!,{u32}`, `src+=3, len-=3`.
  ⇒ `0x82040000+(A<<2)` for type4.
- type3 `0x10044F0C`: pool base `0x82100000`; `dest=0x82100000+(type<<16)+(A<<1)`;
  BE16→LE16 `strh`, `len-=2` while `>=2`. ⇒ `0x82130000+(A<<1)`.
- type6 `0x10044EC4`: identical loop, pool base `0x82200000`.
  ⇒ `0x82260000+(A<<1)`; returns 1.

**Selector helper `0x100465CC(out=r0, stored=r1, trailer3=r2)`**:

- `r1!=0` (stored): copy 3 words `r1→out`, `out[12]=0`, return.
- `r1==0` (LZMA): `r5=r2=&trailer[3]` (word3 = self-VA).
  Optional log gate on bytes `[0xF0093A30]/[0xF0093A31]`.
  `out[0] = [selfVA]` (= trailer A);
  `out[2] = [selfVA+8]` (= unpacked length);
  `out[1] = alloc(out[2])` via `0x1003A110` (pool alloc + zero-fill);
  `wrapper45428(r0=out[1], r1=out[2], r2=[r5+4]=startVA, r3=[r5+8]=packed_len)`;
  `out[12]=1`.
  Wrapper `0x10045428→0x10045444` builds the decoder struct from the
  template at `0x10045478` (`5C 00 00 40 00 00000000…` = props 0x5C,
  dict 4 MiB, unpacked 0 — loaded via `adr r0,#0x2C; ldm`) then calls
  `0x10030B54→0x10047720` core. (Island-A streams are raw LZMA1 with
  no stored header; template supplies props/dict.)
- Free `0x10035424(desc)`: if `desc[12]!=0` free `desc[1]` buffer via
  `0x1003A104(buf, pool 0x100657EC, 512)`; `desc[12]=0`.

### 2.4 Completion handshake

```
bl 0x10028DB4                                   ; post-helper
ldrh/dead; u16[0x82207E76] = 0                  ; @0x1005B9C2-C8
u16[0x83030008] = 1                             ; @0x1005B9CE
r4 = 1<<17; poll u16[0x82207CF4]==0x8888        ; @0x1005B9E0 (timeout bl 0x10043F64 as before)
u16[0x82207CF4] = 0                             ; @0x1005B9E8
byte[0xF009548C] = sel                          ; @0x1005B9EC
return 0
```

### 2.5 Callers (complete set found)

| Caller VA | Via | Selector | Gate / context |
|---|---|---|---|
| `0x103C059A` (alice2) | direct BL | **5** | MP3 setup: `[7E28]=[7E26]=0`, `[7E16]=6`, `[7CA8]\|=3`, `[7CC8]\|=5`; post-poll `[7E16]` |
| `0x103C2C7C` (alice2) | direct BL | **0** | gated by extracted field ∈[3,10]; after: `[7E16]=0x40`, `[7E18]=0x2622/0x622`, `[7CC8]=5` |
| `0xF02AE9B4` (secmain) | BLX veneer `0xF02EAFB8` | **25** | `[7CA8]\|=2`, `[7CC8]\|=5`, `[7E20]=[7E1E]=0`; `0x19` from pool-free `movs` |
| `0xF02DAF1C` (secmain) | BLX veneer | **6001** | skipped if bit2 of `[0xF008E4B0+4]` set |
| `0xF030FF08` (secmain) | BLX veneer | **6001** | bit2 clear AND `0xF0306778()==0` |

Selectors 7, 30, 6002, 6003 have handlers but **no caller found** in
primary/secmain/alice2 (V-negative by BL/BLX + veneer-word scans; U:
indirect pointer-table callers not excluded). Effective loads:
sel0 ⇒ C03+C02; sel5 ⇒ C03+C02+C01+C09+C10; sel25 ⇒ C03+C02+C04;
sel6001 ⇒ C03+C02+C06+C12.

---

## 3. (b) DDL / dynamic-load search

### 3.1 DZ09 fields (for reference)

`DDL_TASK_FLAG` @byte `0x7E86`, `DDL_CHECK_POSITION` @`0x7E88`,
`DDL_TASK_ID` @`0x7E8A` (words `0x3F43/44/45`); neighbours
`DYNAMIC_DOWNLOAD_MCU_STATUS` @`0x7E76`,
`DYNAMIC_DOWNLOAD_STATUS` @`0x7E78`,
`DP2_DDL_MCU_DSP_HAND_SHAKE` @`0x7CF4` (dpram.h lines 1296, 1456–1473).

### 3.2 Methods (all three binaries: primary.bin, secmain.bin,
alice2_decomp_translated.bin; alice2 raw cross-checked for literals)

1. Exact u32 literal search (LE+BE, aligned+unaligned) for every target
   byte address and every plausible base (`0x82207E60`, `0x82207CE0`,
   `0x82207C40`, `0x82200000`, `0x82100000`, `0x83030000`, …).
   (`search_ddl.py`, `_ddl_raw.txt`)
2. Pool census: every aligned u32 in `0x82000000–0x830FFFFF`, then
   Thumb `ldr [pc,#imm]` reference scan in the ±1020 B window
   (679 primary / 678+2 secmain / 50 alice2 refs; ARM refs = 2 false
   positives in data). (`search_refs.py`, `_refs.txt`)
3. Forward dataflow from each DPRAM-control pool
   (`0x82207000–0x82207FFF`, `0x83030000`, `0x82200000/0x82100000`):
   track the loaded register through copies and `adds/subs #imm`
   (220 insns), computing effective addresses of all halfword/byte ops.
   (`dflow_ddl.py`, `_dflow.txt`)
4. BL/BLX (Thumb + ARM) target scan for loader/expanders/selectors/
   generic-copy helpers; veneer-word scan (`target|1` u32 occurrences).
   (`search_bl.py`)
5. Word-index u16 scan (`0x3F43/44/45`, `0x3F3B/3C`, `0x3E7A`) with
   context inspection.
6. String scan: `DDL`, `dynamic`, `download` — zero hits in
   primary/secmain for DDL/dynamic/download (alice2 `dynamic` hit is
   “Applib MIME dynamic table”; `patchInSD` strings are MMI SD-patch,
   unrelated).

### 3.3 Results

**DDL trio (`7E86/88/8A`): zero hits by every method, in all three
binaries (V-negative).** The dflow scan found 12 target-field accesses
total, *all* in the primary loader (7E76×3, 7E78×3, 7CF4×4,
83030008×2 counting poll+clear sites) and zero for the trio. Neighbour
fields are used heavily and are easily confused with the trio, e.g.
secmain `0x82207E7A` (`DP_AUDIO_ASP_COMMON_FLAG_1`, 9 accesses),
`0x7E7E`, `0x7E84` (`DP_TASK4_COSIM_HANDSHAKE`, 6 stores — note:
`7E84+2 = 7E86` would be `TASK_FLAG`, but no `[base,#0x26]` from
`0x82207E60` exists; the `+0x24` base adjustment seen at
`0xF0307FB8` reaches `0x7E8E`, not `0x7E8A`), `0x7CF6/7CF8/7CFA`.
Word-index u16 hits occur at random density (~0–12 per binary per
value, expected by chance in ~1.5 MB) with no DPRAM-pool context.

**Generic computed-copy helpers:** primary `0x10033F22` (→`0x82100000`)
and `0x10033F4A` (→`0x82200000`) implement
`dest=BASE+(bank<<16)+(off<<1)`, u16 count in `r2`, src in `r3` — the
shape that *could* reach `7E86` with `bank=0, off=0x3F43`. **No direct
BL, BLX, or veneer-word caller exists for either helper in any binary**
(V-negative; functions.csv caller_count=0 too). The secmain PCM-sink
copies (`0xF02CD554` etc.) use the same dest formula with ctx
bank/off, but those are sample-stream buffers, and no ctx-init site
storing `0x3F43` was found in the pool-ref scan (S: not a DDL path).

**Bank table:** 14 pairs @`0x100BAF14`
`{(0x82200000,0x800),(0x82200000…0x82260000 step 0x10000,0x8000),
(0x82100000…0x82150000,0x8000)}`, exported by getter `0x10033E1E`
(`[r0]=table; [r1]=14`). No pairing of this table with the DDL trio.

### 3.4 Load protocol as actually implemented (pseudocode summary)

```
; caller (alice2/secmain audio setup): set MP3/DSP regs, then:
loader(sel):
  wait_idle(); nop(); query_flag()          ; entry veneers, results dropped
  poll u16[0x82207E78] bit15 == 0           ; max 10x sleep(1), then clear bit15
  pre_helper()                              ; refcount++, [0x82207410]=0xFFFF
  u16[0x82207E76] = (1<<sel) | 0x8000       ; "download request: task sel"
  u16[0x83030008] = 0                       ; not-ready
  poll u16[0x82207CF4] == 0x8888            ; DSP ack (countdown 1<<17, timeout handler)
  u16[0x82207CF4] = 0
  for each chunk in dispatch(sel):          ; ALWAYS C03,C02 first (unless sel==30)
      desc = selector(id)                   ; trailer -> {A, buf, len}
      expand_typeN(desc)                    ; BE->LE into DSP RAM bank
      free(desc)
  if sel==5: expand C09 via type6
  if sel2(sel): expand_type3(desc)
  post_helper()                             ; refcount--, [0x82207410]=0x000B at zero
  u16[0x82207E76] = 0
  u16[0x83030008] = 1                       ; ready
  poll u16[0x82207CF4] == 0x8888; clear     ; DSP done ack
  byte[0xF009548C] = sel
```

Who writes chunks: **the ARM loader itself**, in one shot per chunk
(full expanded table written by the expander loop; chunk sizes come
from Island-A trailer words — unpacked length in trailer[2], packed
in trailer[5]). There is **no chunked/check-position flow** in this
build: no `CHECK_POSITION` read/write, no per-chunk DSP poll inside
the dispatch (the two `0x8888` polls bracket the whole load).
Semantics of the DZ09 names by analogy: `TASK_FLAG`≈`7E76` role,
`TASK_ID`≈selector latch, `CHECK_POSITION`≈status-bit polling — but
that mapping is **U**; in stock code those addresses are simply never
touched (the `7E86` word in a live DSP dump would read whatever the
DSP's audio task leaves there — S).

Limits of the negative: a access via a RAM-resident pointer to
`0x82207E86` initialised once (store-of-pointer) is not tracked by
method 3; no such pointer-store pool literal exists (method 1: zero
occurrences of the value anywhere, including data tables), and all
observed DPRAM accesses in these images use direct pool+imm form.
Residual risk: **low (S)**.

---

## 4. (c) Residual blob campaign — SOLVED

Full per-attempt log: `residual_attempts.log` (sections A–H below).

### 4.1 Why prior attempts failed

Residual (flash `0xB1B20`) begins `5D 00 00 01 00 00 03 08 …`.
Prior work tried FORMAT_ALONE/RAW at offset 0 (props `0x5C/0x5D`,
dict 4 MiB/1 MiB/64 KiB) and scanned for 13-byte alone headers.
Offset-0 decoding fails instantly: LZMA1 raw/init reads the first
stream byte as the discarded range-coder byte and expects `0x00`;
`0x5D` fails validation (`Corrupt input data`, out=0 — log A1/A4,
all props/dicts). The bytes are a **5-byte header**
`{0x5D, dict_size=0x00010000 LE}` + raw stream starting `0x00`, with
**no unpacked-size field and no end marker** — a format neither
FORMAT_ALONE (needs 13 B) nor the earlier header scan (13 B,
props `0x5C–0x5F` + unpacked <2 MiB) matches.

### 4.2 Discovery path (all logged)

- **B1 (log §B):** skip 5 B, RAW `props=0x5D (lc3,lp0,pb2)`: decodes
  **3,844 B, fails at input 2816** (residual offset 2821). Props
  `0x5C`/`0x5E` fail at byte 0. Dict size 64 KiB vs 4 MiB: identical.
  ⇒ props/header interpretation correct; failure point is *past*
  sub-stream 1's end (no end marker → decoder eats next header).
- **D (log §D):** scan for `{valid props, dict∈powers-of-two,
  next byte==0}` ⇒ **exactly 16 candidates**, all `0x5D/0x10000`,
  at residual offsets `0x0, 0xB23, 0x1A9E, 0x1D2B, 0x2554, 0x2DC9,
  0x3562, 0x46EB, 0x4833, 0x4A17, 0x4F89, 0x531F, 0x5FAE, 0x6A08,
  0x706C, 0x7AFB`. (Broad scan to 9 extra hits are the same headers
  seen 3 bytes early inside the preceding stream's tail — listing in log.)
- **E (log §E):** decode each payload (header+5 … next header) with
  liblzma RAW: **all 16 decode with no error**, output = secmain
  descriptor unpacked size or +1/+2 (range-coder flush artifact,
  last bytes `00`/`0000`).

### 4.3 Secmain descriptor corroboration (V)

Each sub-stream header VA occurs **exactly once** as a u32 in secmain
data, in a descriptor whose words at `src-0x28`/`src-0x24` are
packed/unpacked sizes matching the spans/outputs (packed exact for
1–15; sub16 packed table 3127 vs span 3128 — last residual byte
`0x00` is a pad byte after the stream). Descriptor src-word VAs:
sub1 `0xF0380CCC`, sub2 `0xF0383F08`, sub3 `0xF0384148`,
sub4 `0xF0381114`, sub5 `0xF0381538`, sub6 `0xF03817F4`,
sub7 `0xF0381DD8`, sub8 `0xF0381E98`, sub9 `0xF0381FA8`,
sub10 `0xF03822D8`, sub11 `0xF03824FC`, sub12 `0xF0382A84`,
sub13 `0xF0382EFC`, sub14 `0xF0383180`, sub15 `0xF03835C8`,
sub16 `0xF03839F4`. These sit in the same secmain resource-descriptor
series as Island-B chunks 44–60 (src pointers at `0xF0380640…07CC`,
12-byte `{src,unpacked,packed}` entries) — i.e. the residual is
**assets 61–76 of the same MMI resource family**, in a different
compression framing (raw+5 B header, props `0x5D`/64 KiB, vs
FORMAT_ALONE props `0x5C`/4 MiB for chunks 44–60). Runtime MTK
decoder init (`0x10046FE0` via `0x10046BF0`, arg6=5) reads exactly
this 5-byte header form — the framing is native to MTK's decoder API.

### 4.4 Cross-validation

- **MTK emulation (log §G):** `unicorn_mtk_secmain.py` pattern adapted
  (`mtk_test_sub1.py`): segmented decoder `0x10046BF0`, synthesized
  13 B header first-5-bytes `{5D,dict64k}` + unpacked 3882,
  payload sub1 (2846 B), seg dict 64 KiB zeros →
  status `*segptr=4`, `*packed=0xB1E` (all consumed),
  `*unpacked=3882`, output **byte-identical to liblzma truncated**
  (sha `251dbe0d…b012f0`), 104,877 blocks. (V)
- **Preset-dict independence (log §F):** per sub-stream, C liblzma
  with preset = last 64 KiB of {zeros, Island-B concat} gives
  **identical truncated outputs on all 16** despite disjoint dict
  contents ⇒ no match references preset history. Presets whose last
  byte ≠ `0x00` (secmain `0xFF`, alice2 `0xEA`) error within
  11–61 input bytes — explained by LZMA literal context using the
  previous byte (encoder initial prev-byte = 0); this confirms
  standalone encoding with empty dict. (V/S)
- **Whole-residual preset matrix at offset 0 (log §C1):** all fail
  `consumed=0` regardless of dict (secmain/prepatch/alice2t/alice2r/
  islandBcat/primary/zeros) — the offset-0 failure is framing, not dict.
- **Negative format tests (log §A3, §H):** xz (`Input format not
  supported`), zlib ×3 wbits @0/@5, bz2 @0/@5, zstd @0/@5 — all error
  immediately. ALICE: `unalice.py` → `found b']\x00\x00\x01\x00\x00\x03',
  expected ALICE_2, quitting` (rc=1). LZ4 module unavailable (magic
  also absent). Magics in residual: none (GIF/JPEG/PNG/RIFF/XZ/gzip/
  ALICE/CAKE = 0 hits).
- **Encryption/XOR (log head):** entropy 7.994 (LZMA stream);
  lag-match max 0.0056 @lag1 (random ≈0.0039, no period peak in
  1..64); best single-byte-XOR printable score 0.397 vs plain 0.391
  (no key). ⇒ not XOR/encrypted (V-negative within tests).

### 4.5 Decoded content

`residual_decoded.bin` = concatenation truncated to descriptor
unpacked sizes: **46,826 B, sha256
`5115c3d0ff2abc6c36aa71f7b9c4efb0a8dd71e36b99480687d63aaee8cf0e23`**.
Per-substream (residual off, packed incl. header, unpacked,
truncated sha256 prefix, entropy):

| sub | off | packed | unpacked | sha256[:16] | H |
|---|---|---|---|---|---|
|1|`0x0`|2851|3882|`251dbe0d5dbad85e`|5.94|
|2|`0xB23`|3963|5892|`82ab0d9837571bcd`|5.81|
|3|`0x1A9E`|653|920|`14c03955a20fc212`|5.30|
|4|`0x1D2B`|2089|3377|`b072694bc184b928`|6.00|
|5|`0x2554`|2165|2986|`c3d1c3ed0d89d4c6`|5.88|
|6|`0x2DC9`|1945|2584|`6013d1d206242e88`|5.75|
|7|`0x3562`|4489|5738|`fd99574d70a18689`|6.30|
|8|`0x46EB`|328|322|`3e6f4400577a9328`|5.89|
|9|`0x4833`|484|531|`045b4880ec69908f`|5.82|
|10|`0x4A17`|1394|1609|`947ada5da9b0070b`|6.29|
|11|`0x4F89`|918|1114|`07fc2557e340dec2`|5.93|
|12|`0x531F`|3215|4580|`bec4b6b1d62f0798`|6.50|
|13|`0x5FAE`|2650|3686|`b38f7e7114fab692`|6.17|
|14|`0x6A08`|1636|1985|`c513be79b46641a0`|6.16|
|15|`0x706C`|2703|3857|`00bfb3e5e6f3522d`|6.12|
|16|`0x7AFB`|3127(+1 pad)|3763|`7ebc2c43e7970bbe`|6.36|

Content characterisation (V for bytes, U for semantics): no ASCII
strings ≥6 (except 7 coincidental short runs), no UTF-16, no
GIF/JPEG/PNG/RIFF magics, no duplicates of Island-B chunk outputs.
Subs 6,7,10,11,13,14,15 share head `01 90 12 01 .. 20 01 9. 01 22 01`
and their descriptor word after src is a power of two
(4,16,8,64,256,512,1024 respectively — sub12=128 fits the series
with a different head). Sub3 is mostly `0x07` with a data island.
Given descriptor adjacency to the Island-B 44–51 glyph tables
(3,958 B) and 52–60 language packs, these are most plausibly
**additional MMI font/glyph or image resources** in the same asset
table (S); exact asset semantics per sub-stream remain U (would
need the MMI resource-type registry / descriptor field decode —
descriptor words at `src-0x14/-0x10` look like packed dimensions/
flags but were not fully resolved).

**Ranked remaining hypotheses for content semantics:**
1. (S) MMI font/glyph bitmap tables (same descriptor family as
   chunks 44–51; sub3's `0x07` fill fits sparse glyph data).
2. (U) Small MMI images/icons in raw pixel format (descriptor
   dimension-like words; no image magic because MTK proprietary).
3. (U) Script/bytecode tables for MMI screens. No DSP interpretation
   survives: no code-like structure was required to explain the
   bytes, descriptors are resource-table entries, and the loader
   callers for these assets are the MMI resource path, not the
   Island-A DSP loader (different framing/decoder entry).

---

## 5. Gap G1 disposition

- Residual blob: **closed** — 16 raw LZMA1 sub-streams, fully decoded,
  cross-validated by MTK emulation + secmain descriptors.
- DSP patch loading: **mechanism identified** for this build —
  Island-A loader + `7E76/7E78/7CF4/83030008` handshake loads audio
  DSP coefficient/table segments at boot/runtime (selectors 0/5/25/
  6001 from audio callers). The DZ09 `DDL_*` trio is **not used** in
  this build (V-negative). Where GSM L1 DSP *code* lives remains U —
  no patch blob for it was found in any searched corpus; the
  evidence still points to ROM-resident DSP base code (prior
  RESEARCH §3.5/§8), with Island-A supplying tables, not L1 code.

## 6. Reproduction

```sh
cd /tmp/opencode/re2/dsp
python3 disasm_loader.py                 # loader_disasm.txt (loader cluster; caller sections appended in this pass — see _ctx regeneration note in log)
python3 search_ddl.py                    # literal census
python3 search_refs.py                   # pool-ref census (_refs.txt)
python3 dflow_ddl.py                     # effective-address dflow (_dflow.txt)
python3 search_bl.py                     # BL/BLX caller scans
make_csv.py                              # ddl_sites.csv (python3 make_csv.py)
gcc -O2 -o lzma_raw_preset2 lzma_raw_preset2.c -llzma
python3 campaign_residual.py             # residual_attempts.log + residual_decoded.bin + subNN.bin
python3 mtk_test_sub1.py 3882            # MTK emulation cross-check (sub1)
rm -f zeros4m.bin                        # campaign recreates if needed
```

Note: `loader_disasm.txt` was generated by `disasm_loader.py` plus an
appended caller/veneer section (alice2 ×2, secmain ×3, entry veneers)
generated inline in this pass; rerunning `disasm_loader.py` alone
regenerates the loader-cluster portion (it overwrites the file) —
the appended sections are reproduced by the disasm snippets in
`disasm_contexts.py` / session log. Treat the shipped
`loader_disasm.txt` as the artifact of record.

## 7. Artifact index (this directory)

| File | Contents |
|---|---|
| `REPORT.md` | this report |
| `loader_disasm.txt` | loader + sel1/sel2 + helper + expanders + wrapper + pre/post + generic copies + 5 callers + veneers (1,322 lines) |
| `ddl_sites.csv` | 50 rows: every DDL/handshake site VA + negative-search rows per binary/field |
| `residual_attempts.log` | every decode attempt with exact params/outcome (§A–H) |
| `residual_decoded.bin` | 46,826 B concat, sha `5115c3d0…c0e23` |
| `residual_decoded/subNN.bin` | 16 per-substream decoded outputs |
| `residual.bin`, `residual_off5.bin` | raw residual / payload-after-first-header |
| `campaign_residual.py`, `mtk_test_sub1.py`, `lzma_raw_preset2.c` | reproducers |
| `search_ddl.py`, `search_refs.py`, `dflow_ddl.py`, `search_bl.py`, `disasm_loader.py`, `disasm_contexts.py`, `make_csv.py` | search/disasm reproducers |
| `_ddl_raw.txt`, `_refs.txt`, `_dflow.txt`, `_dflow_near.csv` | raw search outputs |
