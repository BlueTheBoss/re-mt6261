# Lava A3 (MT6261) — Stock MPU/Cache Region Table Reverse Engineering

**Date:** 2026-12-13 · **Question:** what is the stock firmware's exact MPU region
table — every region, address range and attribute programmed by BROM/BL1/EXT/MAUI?

**Answer in one line:** there is no static table in flash. The boot state is *computed*
by two small programs — a cache-region programmer (`0x1000BAE4`, called once) and an
MPU-region-0 setter (`0x1000B3C8`) — plus a descriptor-driven runtime API
(`0x100C2408/C2454/C24D6/…`) that MAUI tasks use to add/remove regions dynamically.
Below is the complete, byte-verified picture. Confidence: **V** = verified in
disassembly this pass, **U** = unresolved (flagged inline).

Reproducer: inline Capstone scripts used throughout (primary.bin @VA `0x1000A5B0`,
secmain @`0xF02684CC`, ALICE_2 @`0x1024C800`, brom.bin @`0xFFF00000`, dump.bin XIP
@`0x10000000`). No hardware was used for this document.

---

## 1. Hardware: two controllers, two tables

| Controller | Base | Region storage |
|---|---|---|
| AHB **Cache** | `0xA0530000` | Region entries at `+0x1000`, 8 B each: `{u32 ctrl, u32 start}`. Enable bits in `CACHE_EN @+0x2C` (bit n = entry n). `CACHE_CON @+0x00` (u16), `CACHE_OP @+0x04` (op=3 = invalidate/disable sequence used by stock init). |
| AHB **MPU** | `0xA0540000` | 16 regions: `RSTART(n) @+0x00+n*4`, `REND(n) @+0x40+n*4` (16×u32 each). Disabled marker written by remove-all = `0xC0` (see §4). |

Our `firmware/hal/mt6261.h` already defines `MPU_RSTART(n)/MPU_REND(n)` and
`CACHE_CON/CACHE_OP/CACHE_EN` matching this layout (V).

`lava_dbg.py` write-denylists both ranges (`0xA0530000–0xA053FFFF` CACHE,
`0xA0540000–0xA054FFFF` MPU) — correct: poking them from the console can hang the bus.

**CP15 is a red herring (V):** exhaustive Capstone scans of BROM/EXT/primary/sec-main/
ALICE_2 found **no CP15 MPU programming** (c2/c3/c5/c6/c9 `mcr` sequences). All
protection is via the two AHB controllers above. (Apparent `p15` hits in ARM-mode
linear scans are Thumb-code bytes misdecoded as ARM — false positives.)

---

## 2. The exact boot-programmed region table (V)

Only **two** programming actions execute at stock boot before MAUI tasks run.
Both live in primary stage-2 area, reached from the init stub chain at
`0x1000B414` (via SRAM-veneer/vector dispatch — no direct `BL` exists in any image;
see §6).

### 2.1 Cache region table — one entry (`0x1000BAE4` called from `0x1000B3C8`)

`0x1000BAE4(addr=r0, attr=r1, total=r2)` is a generic region-table builder:

- Splits `[addr, addr+total)` into power-of-two, naturally-aligned blocks
  (largest aligned block ≤ remaining, ≤64 MB), looping until `total` consumed.
- Size encoding: sweep `r6` from `0x11` down while shifting `0x4000000` right
  until `block ≥ r3` ⇒ `size_code = log2(block) − 9` (verified by simulation:
  block `0x400000` → code 13, and `2^(13+9) = 0x400000` ✓).
- Entry write at `0xA0531000 + index*8`: `+4 = block_addr`,
  `+0 = attr | (size_code<<1) | 1` (bit0 = enable).

Called once at boot (`0x1000B3D8` inside `0x1000B3C8`) with
`(r0=0, r1=0xF0000000, r2=0x400000)`. Alignment loop yields a single block:

| Cache entry | ctrl (raw) | start (raw) | decoded |
|---|---|---|---|
| 0 | **`0xF000001B`** | **`0x00000000`** | attr `0xF0000000`, size_code 13 → **4 MB**, enabled. Covers address window `0x00000000–0x003FFFFF` (bank-0 aliasing window: boot/view of flash+PSRAM depending on `EMI_REMAP`). |

No other `0x1000BAE4` call sites exist in any image (exhaustive Thumb BL/B.W scan
with Capstone verification — the only hit is `0x1000B3D8`). **The stock cache table
therefore contains exactly this one entry at boot.**

### 2.2 MPU region 0 (`0x1000B3C8`, also sets CACHE_EN)

After the cache-entry call, `0x1000B3C8` programs MPU region 0 and enables the cache:

```c
// value source: fn 0x10035444() == ldr r0,=0x1000A000; bx lr  (MAUI load base)
RSTART(0) = ((0x1000A000 >> 27) + 0xFF + 1)          // = 0x102
REND(0)   = ((0x1000A000 >> 27) << 27) + 0x1000      // = 0x10001000
*(u32*)(0xA053002C) |= 1;                            // CACHE_EN bit0
```

Raw register values (V): **`RSTART(0)=0x00000102`, `REND(0)=0x10001000`**.

**Encoding caveat (U):** the descriptor API (§4) stores *raw* aligned addresses
into RSTART/REND, yet this boot setter stores `0x102` — which only makes sense as
an encoded form (`addr[31:20]=0x100` in bits[11:0] plus low flag bits `0x2`, or
`(addr>>27)+0x100`). Both occupations coincide numerically for base `0x1000A000`,
so the exact field split cannot be settled from this call site alone. What is
certain: the *values written* are those above, and region 0 is the only MPU region
programmed at boot. Replicating stock exactly = write these two raw values.

REND `0x10001000` = flash XIP base + 4 KiB suggests region 0 guards the first
flash page (GFH/SF_BOOT header area at `0x10000000`) in whatever encoding RSTART uses.

### 2.3 Everything else is disabled at boot

- MPU regions 1–15: never written by boot code (no other RSTART/REND stores exist
  outside the descriptor API in §4, which is runtime-driven).
- Cache entries 1+: never written at boot (single `BAE4` call).
- BROM contains pool words `0xA0530000`/`0xA0540000` @`0xFFF00444/448` but **no code
  references them** (exhaustive ARM LDR-literal scan: 0 hits) and nothing in
  BL1/EXT/dump references those BROM addresses either — they are dormant BROM
  data-table entries, not a programmed table. BL1/EXT contain no MPU/CACHE
  programming code for regions (EXT's single `0xA0540000` pool @`0x10006080` sits
  inside a string/data table, never referenced by LDR).

**Exact stock boot table (complete):**

| Controller | Index | Start (reg) | End/Size (reg) | Attr/ctrl |
|---|---|---|---|---|
| CACHE | 0 | `0x00000000` | size_code 13 → 4 MB | `0xF000001B` (attr `0xF0000000`, enabled) |
| CACHE | 1–15 | — | — | never written at boot |
| MPU | 0 | `0x00000102` (raw) | `0x10001000` (raw) | — (region-enable semantics in HW) |
| MPU | 1–15 | — | — | never written at boot |

---

## 3. Cache/MPU init function `0x1000B3C8` (V, full transcription)

```c
void stage2_cache_mpu_init(void) {   // entered via stage-2 stub dispatch from 0x1000B414
    cache_add_regions(0x00000000, 0xF0000000, 0x400000);   // 0x1000BAE4: 1 entry (above)
    u32 base = f35444();                                    // returns 0x1000A000
    MPU_RSTART(0) = (base >> 27) + 0x100;                   // 0x102
    MPU_REND(0)   = (base & ~0x7FFFFFF) + 0x1000;           // 0x10001000
    *(u32*)0xA053002C |= 1;                                 // CACHE_EN.enable entry0
}
```

`0x10035444` is a one-instruction getter (`ldr r0,=0x1000A000; bx lr`) — the MAUI
load-base constant, referenced as a pool by many functions.

---

## 4. Runtime descriptor API @`0x100C2408` cluster (V)

MAUI's memory driver (in primary tail, pools @`0x100C25A0/A8`) programs regions at
runtime from caller-supplied descriptors. This is the *mechanism* stock tasks use;
the descriptors themselves are built in RAM by callers (no static descriptor table
exists in flash — searched: no descriptor-shaped arrays beyond the OS-pool table
in §5).

### 4.1 Descriptor struct (input to add-functions)

| Off | Type | Meaning |
|---|---|---|
| +0x00 | u32 | start address |
| +0x04 | u32 | size (bytes) |
| +0x08 | u16 | region id/index (0–15) |
| +0x0A | u8 (v2) / u16 (v1) | attribute bits ORed into RSTART low bits |
| +0x0B | u8 (v2 only) | if ≠0, RSTART attr gains `0x100` |

### 4.2 Add-region v1 `0x100C2454(desc)`

1. Round size up to next power of two ≥ size (loop from `1<<26` halving).
2. `start_aligned = start & ~0xFFF`; if `desc[+0x0A]!=0` attr |= `0x100`.
3. `start_aligned |= attr`; call flush helper `0x100C2A8C(start_aligned, start+size)`.
4. `RSTART(id) = start_aligned` (raw address — see §2.2 encoding caveat);
   `REND(id) = start + size` (unrounded sum).
5. `CACHE_EN |= 1<<id`; flush helper again.

### 4.3 Add-region v2 `0x100C24D6(desc)`

As v1, plus: attr from byte `+0x0A` always ORed, `+0x0B`≠0 adds `0x100`;
after programming, `CACHE_CON |= 2` (entry-enable global bit) in addition to
`CACHE_EN |= 1<<id`.

### 4.4 Init `0x100C2408(arg0,arg1)`

1. Flush helper `0x100C2A8C(arg0,arg1)` pass-through.
2. `CACHE_CON &= ~0xD` (clear bits 3,2,0); `CACHE_OP = 3`;
   zero `0xA0530008..0xA0530024` (cache ctrl words for entries 0–3 region slots).
3. If both args ≠0: `CACHE_CON = (CACHE_CON & ~0x300) | (arg0 | 0x808D)`
   (stock enables cache with attr pattern `0x808D` — bits: enable + writeback-ish
   policy flags; exact field semantics U).
4. Flush helper `0x100C2AC8()`.

Referenced as init-fn pointer in two primary data tables:
`0x100148E4` (OS pool descriptor area: adjacent `"SYSPOOL"`/`"INTSRAM"` name
strings with `{fn=0x100C2408, base=0x70008000, size=0xBC4}`-shaped entries) and
`0x10060694` (same-shaped descriptor array in primary data). This ties the
cache/MPU init to MAUI OS pool bring-up, not to a static region table.

### 4.5 Remove / clear / readout

- `0x100C24AC` (clear-all): `CACHE_CON` bit0 cleared (via `lsrs/lsls #1` mask);
  loop i=0..15: if bit i set in header bitmap `u16[0xF005C71C+2]`, `RSTART(i)=0`.
- `0x100C253A` (remove-all): `CACHE_CON &= ~2`; loop: if bitmap bit set,
  `RSTART(i)=0xC0` (**disabled marker**).
- `0x100C2564` (readout): copies cache regs `0xA0530008..0xA0530028` (4×8 B
  entries) into caller buffer — the only stock *reader* of the cache table.
- `0x100C2596`: `CACHE_OP=3` then tail-calls remove-all (`0x100C253A`).

Bitmap header @`0xF005C71C` (sec-main RAM): `+2` u16 = used-region bitmap
(bit i ⇔ region i programmed). Full header layout beyond +2 not transcribed (U).

---

## 5. Census — every MPU/CACHE writer in the stock images (V)

Exhaustive pool-reference census (all `0xA0530000`/`0xA0540000` literal pools +
all LDR-literal references to them, all images):

| Writer | Controller | Effect |
|---|---|---|
| `0x1000B3C8` (via BAE4) | CACHE + MPU r0 | boot: cache entry0 (4 MB @0) + MPU region0 + CACHE_EN bit0 |
| `0x1000BAE4` | CACHE table | generic: append `{ctrl,start}` entries @`0xA0531000` (only called by B3C8) |
| `0x100C2408` | CACHE | init: disable, OP=3, zero ctrl words, enable w/ attr `0x808D\|arg0` |
| `0x100C2454` / `0x100C24D6` | MPU + CACHE_EN (+CON bit1 in v2) | add region from descriptor |
| `0x100C24AC` | MPU + CACHE_CON | clear all RSTART (bitmap-gated) |
| `0x100C253A` | MPU + CACHE_CON | remove all: RSTART=`0xC0` (bitmap-gated) |
| `0x100C2596` | CACHE_OP=3 → remove-all | cache invalidate + remove |
| BROM (pools only) | — | `0xA0530000/0xA0540000` words @`0xFFF00444/448`, referenced by **no code** in any image |
| BL1 / EXT | — | no MPU/CACHE region programming (EXT `0xA0540000` pool is in a string table, unreferenced) |

Other `0xA0530000` pools in primary (`0x1000F238`, `0x10015BB8`, `0x1001F5A4`,
`0x1004ED54`, `0x10051684/E0`, `0x100C2D18`, `0x1000B410`): referenced from
LCD/cache-flush and misc drivers for `CACHE_OP/CACHE_EN` operations (flush/invalidate
around DMA), **not** region programming (spot-checked; full per-site audit is §7 TODO).

---

## 6. Invocation chain (S/U)

- Stage-2 init @`0x1000B414` calls 14 stub functions then `blx 0x100429F0`
  (scheduler dispatch). The cache/MPU setter `0x1000B3C8` and builder
  `0x1000BAE4` have **no direct BL/B.W callers anywhere** (exhaustive scan) —
  they are reached through the stub/veneer dispatch (SRAM veneers @`0x70008xxx`
  and/or sec-main veneer table @`0xF02E5640`, cf. AUDIO_RESEARCH §10), consistent
  with how sec-main reaches primary functions everywhere else in this firmware.
- Descriptor-add functions (`0x100C2454/D6`) similarly have no direct callers;
  their descriptors are built by MAUI memory-driver tasks (DRVBMT-adjacent) at
  runtime. **No static descriptor instances exist in flash data** (searched for
  descriptor-shaped records feeding these APIs; the only static references are
  the OS-pool descriptor tables pointing at the *init* fn `0x100C2408`).

So the "exact MPU region table" of stock, as executed, is:

> **Cache:** 1 entry `{ctrl 0xF000001B, start 0x00000000}` = 4 MB @ bank-0 window, enabled.
> **MPU:** region 0 only, `RSTART=0x00000102`, `REND=0x10001000` (raw values, §2.2 caveat).
> **Runtime:** regions 1–15 available via descriptor API; none statically configured.

---

## 7. Implications for our firmware & open items

Our `boot/start.S` currently **disables** cache/MPU (`CACHE_OP=3`, `CACHE_CON[1:0]`
cleared, per `docs/HARDWARE_NOTES.md` §3) — a deliberate deviation that works, but
means our memory map differs from stock: stock runs with the 4 MB bank-0 window
cacheable (entry0 attr `0xF0000000`) and flash-page-0 MPU-guarded. Options:

1. **Stock-exact:** replicate §3 verbatim in `start.S` (BAE4-equivalent single entry
   + RSTART0/REND0 raw values + CACHE_EN bit0). Risk: RSTART encoding ambiguity
   (§2.2) — copying raw values is safe (same silicon), interpreting them is not needed.
2. **Keep disabled** (current): simpler, proven in our stack; only diverges if
   stock-only code paths (e.g. LCD DMA coherency) depend on cache presence.

Open items (U): exact RSTART field encoding; CACHE_CON attr bits (`0x808D`
semantics, `0xF0000000` cache-attr field meaning); descriptor bitmap header
fields beyond +2 at `0xF005C71C`; per-site audit of the 8 non-programming
`0xA0530000` pool references; sec-main init caller that dispatches to
`0x1000B3C8` (veneer chain); runtime descriptor *instances* built by MAUI tasks
(which regions 1–15 stock actually adds during normal operation — needs the
DRVBMT/memory-driver task transcription, or a RAM dump of `0xA0540000` +
`0xA0531000` from a running stock phone, which would settle §2.2 encoding and
the runtime table in one shot).

## 8. Reproduction

```sh
# Pools census + BAE4/B3C8/API disassembly: inline Capstone scripts in session history;
# key addresses: BAE4 0x1000BAE4, setter 0x1000B3C8, init 0x100C2408,
# add v1 0x100C2454, add v2 0x100C24D6, clear 0x100C24AC, remove 0x100C253A,
# readout 0x100C2564, invalidate+remove 0x100C2596, pools 0x100C25A0/A4/A8/AC.
# Cross-check cache entry decode: size_code 13 -> 2^(13+9) = 0x400000 (simulated loop).
```

Cross-refs: `RESEARCH.md` §2 (boot chain), `AUDIO_RESEARCH.md` §10 (veneer dispatch),
`docs/HARDWARE_NOTES.md` §3 (cache/MPU note), `firmware/hal/mt6261.h` (register defines),
`firmware/boot/start.S` (our current disable sequence).
