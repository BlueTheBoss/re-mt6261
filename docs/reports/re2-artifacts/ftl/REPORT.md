# Lava A3 (MT6261) — FTL/NVRAM write-protocol close-out

**Date:** 2026-12-13 · **Scope:** erase-wrapper hunt, FTL mount/repair/GC/type-writer
transcription, NVRAM LID defaults table, FTL logical inventory.
**Method:** Capstone 5.0.7 Thumb disassembly of `primary.bin`
(`/tmp/opencode/re_work/primary_inventory/primary.bin`, VA = file_off + `0x1000A5B0`,
verified byte-identical to `dump.bin[0xA5B0:]`) and `dump.bin` (VA = file_off +
`0x10000000`), BL-target census, literal-pool scans. Reuses
`/tmp/opencode/re_work/sd_re/sd_disasm.txt` where noted. DZ09 cross-check:
`/tmp/opencode/deep_research/DZ09/Source/System/sf.c` + `Lib/MT6261/Drivers/sfi.c/.h`.
Confidence: **V** verified in disasm this pass, **S** strong evidence, **U** open.

**Privacy:** structure only. No IMEI/calibration/BD_ADDR/BT-key values appear here;
file contents were hashed, never printed. MP0C_003 header is a static text
identifier (see §4), not device data.

Deliverables in this directory: `REPORT.md`, `erase_hunt.csv`, `nvram_lids.csv`,
`ftl_files.csv`. Work scripts/disasm in `work/`.

---

## 1. Executive summary

1. **The missing erase wrapper is found (V).** At the FTL layer it is
   `0x1003A396` — invalidate-type-then-erase dispatch through an ops table.
   At the DAL/SFI layer the actual sector erase is `0x100BBA34` (one block)
   driven by `0x100BBA80` (range), using the DZ09-identical sequence
   WREN → Cmd+Addr → WaitReady with GPRAM/MAC registers (§2).
2. **SD_RESEARCH §5 layering was conflated (correction).** `0x1000B058/070` are
   SRAM-veneer *field load/store* helpers, not NOR program primitives; the
   "read" wrapper `0x1003A564` and "byte-program" `0x1003A584` are FTL-layer
   dispatches through a RAM ops table at `[ctx+4]+8/+0x10`, not raw SFI calls.
   Raw SFI lives in a DAL copy at primary `0x100BB400–0x100BBE7E` (mirrored in
   EXT bootloader at `0x10008C00–0x100099xx`).
3. **FTL geometry corrected:** 73 mapped blocks `0x2B5000–0x2FE000`
   (65× type `0x39`, 1× `0x3D`, 7× `0xFD`), plus backup-pool blocks
   `0x2FE000–0x300000` which are *not* FTL blocks. 445 valid logical sectors
   (V, §5).
4. **NVRAM LID table decoded (V structure):** 107 records × 0x20 B at
   `0x100C13B0–0x100C2110`; LID id is the u16 at +0x14 (MP33_004→79 ✓,
   MP0C_003→182). Defaults pointers are RAM (sec-main) addresses; plaintext
   defaults exist only for the 24 backup-pool entries (hashed in CSV) (§4).
5. **MP0C_003 is 1000 records × 44 B** (pitch verified from nonzero-run
   offsets), not phonebook semantics — header + per-record flag byte at +42.
   MP33_004 (BT LID79) is **absent** from the device FTL inventory (V, §5).

---

## 2. Erase hunt (primary goal)

### 2.1 Where the layers actually are

```
FTL ctx (RAM struct, r4 in mount code)
  ctx+0x04 -> loads ops-struct B (via veneer load 0x1000B070)
     B+0x08  block-header fetch fn     (used by 0x1003A564)
     B+0x0C  erase fn, mode==1         (used by 0x1003A396)
     B+0x10  byte/word program fn      (used by 0x1003A584, 0x10038EB4 via it)
     B+0x14  fn, mode!=1               (used by 0x1003A396)
  ctx+0x08 -> loads devbase (DAL device struct, passed as r0 to all ops fns)
  ctx+0x0C, +0x10 -> per-block u16 state arrays (repair loop clears [idx*2])
  ctx+0x58 -> partition block-count/bound array (0x1003A468 walks it)
  ctx+0x78 -> partition count            (GC outer loop bound via load)
  ctx+0xA6 -> per-partition seq/stream array (0x10029CD4, repair FD path)
  ctx+0xC6..0xCE, +0xE2, +0xE6 -> counters/free-list words (mount init stores)
  ctx+0x116..0x12E -> FTL callback fn pointers stored by mount init
                    (0x10024E85, 0x10026CF5, 0x1002A091, 0x10029CD5 — V stores)
```

Veneers (V): `0x1000B058`→SRAM `0x70008ACC`, `0x1000B060`→`0x700086C1`,
`0x1000B068`→`0x70008685`, `0x1000B070`→`0x70008AEC` (ARM `LDR PC,[PC,#-4]`
table at `0x1000B000`). Usage census (hundreds of sites) proves:

```c
u32 field_load(u32 *field_ptr)              // 0x1000B070, r0=field_ptr
void field_store(u32 value, u32 *field_ptr) // 0x1000B058, r0=value, r1=field_ptr
```

e.g. mount init stores callback pointers with
`field_store(0x10024E85, ctx+0x116)`; repair clears
`((u16*)field_load(ctx+0x10))[idx]=0`. The identical helpers are veneered
inside the DAL at `0x100BBC10` (=`0x70008AEC` load) and `0x100BBC18/BBC20`
(=IRQ restore/disable, `0x700086C1/685`). **Correction to SD_RESEARCH §5.2/§5.3:**
"word-program veneer `0x1000B058`" is a mislabel — it never touches NOR.

### 2.2 FTL erase wrapper — `0x1003A396` (V)

```c
// r0=ctx, r1=block_idx, r2=mode   (12 callers: mode=1 x11, mode=0 x1 @0x1002A06E)
void ftl_erase_block(ctx, idx, mode) {
    hdr = ftl_read_header(ctx, idx);            // 0x1003A564
    if (hdr[3] != 0) {                          // type byte nonzero?
        copy4(stack, hdr[0..3]); stack[3] = 0;  // invalidate stage -> 0x00
        prog = load(ctx+4)->ops[0x10];
        prog(devbase(ctx+8), hdr+3, stack+3, 1);// 1-byte NOR program
    }
    fn = (mode == 1) ? ops(B)[0x0C] : ops(B)[0x14];
    fn(devbase(ctx+8), idx);                    // <-- the erase dispatch
}
```

Callers (V, BL census): mount scan `0x10021C7C` (seq>2 duplicate),
`0x10021CEA` (post-normalise), `0x10021DBA` (unknown/FE types),
GC `0x10025A50`, format-ish `0x10025DDC/E36/EAC/F2E`, write path
`0x1002A042` (mode=1) / `0x1002A06E` (mode=0), normalise tail
`0x100357C6`, plus `0x100160CA`. All mode=1 except `0x1002A06E`
(gated on a ctx field ==3 vs ==1 at `0x1002A038`).

**Which ops slot is the sector erase?** `+0x0C` is used by every
mount/GC/format invalidation path and is therefore the per-block erase
(S). `+0x14` (single mode=0 caller) is a second erase-like operation
(format/range?) — **U** exact identity. No flash pointer table to the
BB-region DAL exists (searched all u32 values, aligned and unaligned):
the ops struct and its fn pointers are RAM/SRAM-resident at runtime, so
the exact flash VA behind `+0x0C/+0x14` cannot be named from the image
(**U**); semantically they dispatch to the DAL erase below.

### 2.3 DAL/SFI erase — `0x100BBA34` / `0x100BBA80` (V) + register pseudocode

The plaintext DAL at `0x100BB404–0x100BBE7E` is the stock
`flash_mtd_sf_dal`/`combo_flash_nor` code (same code mirrored in EXT at
`0x10008DC8+`, verified instruction-identical at the sampled sites, S).
Device struct `dev` fields used: `+0x80+0x30`→config ptr, `+0xB0`=config
ptr alias, `+0xBA` u16 EraseSupport mask, `+0xC0+4` mode byte (2=erase),
`+0xC0+5` addr-length (3/4), `+0xC0+6` u16 CS index, `+0xC0+8` flags
(bit4 selects WREN path), `+0xC4` timeout byte.

Config struct (RAM, runtime-filled; **no plaintext table with
`06,?, ?, ?, ?,20,52,D8` exists in dump.bin — searched, V negative**):
`+1`=WREN opcode packed word, `+2/+3`=DPD/reset opcodes,
`+5`=selected erase opcode, `+6/+7/+8`=erase 4K/32K/64K opcodes,
`+0xF`=READ_SR2 opcode, `+0x10`=READ_SR1 opcode, `+0x11`=SR-flip opcode.
For the fitted Winbond 4 MB (`EF 70 16`, CMEM_ID_INFO) the standard values
`0x06 / 0x20 / 0x52 / 0xD8 / 0x05` are **S** (DZ09 agreement, below);
exact RAM table bytes are **U** (built at runtime).

```c
// 0x100BBA34: erase one block. r0=dev, r1=addr
void dal_erase_block(dev, addr) {
    cfg2 = dev+0xC0;
    if (!(cfg2->flags_word+8 & (1<<4))) dal_cmd_write_via_BB73A(dev, cfg[1], 1); // WREN alt path (0x100BB90C)
    saved = irq_disable();                                  // veneer 0x100BBC20
    if (cfg2->flags & (1<<4))
        sfi_cmd_write_packed(cs=cfg2->cs, packed=cfg[1]);   // 0x100BBD3C, WREN (count=1 if 0x06)
    ram_flag[0xF00A7C78] = 1;
    sfi_cmd_addr_write(cs, cmd=cfg[5], addr, addrlen=cfg2->addrlen); // 0x100BBD7A
    irq_restore(saved);                                     // veneer 0x100BBC18
}

// 0x100BBA80: erase range (DZ09 SF_Erase analogue). r0=dev, r1=addr (+stack args)
void dal_erase_range(dev, addr) {
    dev->mode = 2;                                          // [dev+0xC4]=2
    wait_ready_must(dev, addr);                             // 0x100BB7AC loop while == -121
    support = *(u16*)(dev+0xBA);  size = dev[+0x18] via 0x100BBBE8;
    blocksize = smallest_blocksize_in(support, size);       // bit-count loop @0x100BBAB4:
        // 1<<(bitpos+10); classify 0x1000->cfg[6], 0x8000->cfg[7], 0x10000->cfg[8]
    cfg[5] = selected_opcode;
    nblocks = ...; addr_cursor = addr;
    while (nblocks-- > 0) {
        dal_erase_block(dev, addr_cursor);
        wait_ready(dev, addr_cursor);
        addr_cursor += blocksize;
    }
    dev->mode = 0; dal_unlock_counters(dev);                // 0x100BB668
}
```

SFI primitives (all **V**, register values verified against DZ09
`sfi.h/sfi.c` — identical):

```c
// 0x100BBD7A  SFI_DeviceCmdAddrWrite(cs, cmd, addr, addrlen)
GPRAM = 0xA0140800;  MAC = 0xA0140000;
swapped = bswap32(addr);                                    // 0x100BBC70
if (addrlen == 3) { GPRAM[0] = (swapped>>8<<8) | cmd; }
else              { GPRAM[0] = (swapped<<8) | cmd; GPRAM[1] = swapped>>24; }
MAC_OUTL(0xA0140010) = addrlen + 1;  MAC_INL(0xA0140014) = 0;
mac_enable(cs); mac_wait(cs);

// 0x100BBD3C  packed cmd write: count nonzero bytes of packed word -> MAC_OUTL, GPRAM[0]=packed
// 0x100BB404  read-byte:  GPRAM[0]=cmd; MAC_OUTL=1; MAC_INL=1; return GPRAM[0]>>8 & 0xFF

// 0x100BBC8A  MACEnable(cs)   (DZ09 SFI_MACEnable)
MISC_CTL3(0xA0140044) |= 1<<9;                              // mask AHB ch2
v = MAC_CTL(0xA0140000);
if (cs==0 && (DIRECT_CTL(0xA0140004)>>31)) v |= 1<<4;       // MAC_SIO_SEL (QPI)
if (cs==1 && ([0xA0140040]>>31))        v |= 1<<4;
v |= 1<<3;                                                  // MAC_EN
while (!(MISC_CTL3>>13 & 1)) ;                              // CH2 idle
while (!(MISC_CTL(0xA0140008)>>8 & 1)) ;                    // REQ_IDLE
MAC_CTL = v;

// 0x100BBD2C = Trigger(0x100BBD04) + Leave(0x100BBCCE)      (DZ09 SFI_MACTrigger/Leave)
MAC_CTL |= 0xC; if (cs==1) MAC_CTL |= 1<<28;                // TRIG|MAC_EN (+MAC_SEL)
while (!(MAC_CTL>>1 & 1)) ; while (MAC_CTL & 1) ;           // WIP_READY set, WIP clear
MAC_CTL &= 0xEFFFFFEB; while (MAC_CTL>>1 & 1) ;             // clear TRIG/SIO/SEL
MAC_CTL &= ~8; while (MAC_CTL & 8) ;                        // MAC_EN off
if (!ram_flag[0xF00A7C78]) MISC_CTL3 &= ~(1<<9);
```

**DZ09 agreement (V):** `SF_EraseBlock4K` = WREN(`0x06`) +
`SFI_DeviceCmdAddr3Write(0x20, addr)` + poll SR(`0x05`) bit0 — identical
structure/opcodes/register layout to `0x100BBA34+0x100BBD7A+0x100BB7AC`.
DZ09 `SF_Erase` block-size selection (0x1000/0x8000/0x10000 via
`EraseSupport`) matches `0x100BBA80`'s classification exactly.

### 2.4 Ranked candidates

See `erase_hunt.csv` (14 rows). Headline: **FTL erase VA = `0x1003A396`;
DAL erase VA = `0x100BBA34` (block) / `0x100BBA80` (range);
CmdAddrWrite VA = `0x100BBD7A`.** Remaining U: RAM ops-table targets
behind `+0x0C/+0x14`, exact config-table opcode bytes (runtime RAM).

---

## 3. FTL write protocol transcription (verified, with corrections)

Block header (32 B): `+0 u16 seq`, `+2 u8 =0 in current dump (b2 varies:
0x54-block is backup pool)`, `+3 u8 type`, `+4..+0x1F u32 entries[7]`
(top byte state: `FF` erased, `C0` valid, `00` invalidated, intermediate
commit bytes `CC/C3/CF/FC/3C/38/E0/F0/F8` — see normalise). Logical sector
= entry & 0xFFFF when top byte `C0`. Data: 7×512 B at +0x20. (**V**, reader
in `hal/nor.c` + this pass's Python replica agree on all 445 mappings.)

Type stages (NOR bit-clearing, **V** from prog sites): `FF` erased →
ops-prog `FD` (claim, `0x10029CD4`) → `BD→7D` (written stages) → `3D`
(committed data) → `39` (forming, normalised) → meta `21` (from `29/31`
downgrade). Entry top-byte finalisation `FC→3C→…→C3→00` vs `CC→C0` is
partially traced (**U** exact transition table; observed prog values V).

### 3.1 Wrappers

```c
// 0x1003A564 read_header(ctx, idx) -> hdr*   (NOT raw NOR read)
dev = field_load(ctx+8); B = field_load(ctx+4);
return B->ops[+8](dev, idx, 0);

// 0x1003A584 prog(ctx, dst, src, len) -> status  (NOT raw byte-program)
dev = field_load(ctx+8); B = field_load(ctx+4);
rc = B->ops[+0x10](dev, idx_from_stack, src, len);
if (rc != -1) return rc;
// fallback (V): RAM err struct 0xF0095490: [0x20]=idx, [0x24]=src (if changed),
//   [0x2C]=len; then call fn = field_load(ctx+0x11E) with (ctx)
field_store(idx, 0xF0095490+0x20); ...

// 0x1003A468 partition_of(ctx, lsec_or_blockidx) -> partition index   (V)
//   walks cumulative u32 bounds array at ctx+0x58 (via field_load per entry):
//   sum=load(ctx+0x58); i=0; while (sum<=arg) { i++; sum+=load(ctx+0x58+i*4); } return i;

// 0x10038EB4 type_writer(ctx, idx, new_type)   (V, SD_RESEARCH correct)
hdr = read_header(ctx, idx); memcpy(stack4, hdr, 4); stack[3] = new_type;
prog(ctx, hdr+3, stack+3, 1);   // via 0x1003A584
```

### 3.2 Mount scan — loop at `0x10021B20` in the big init function (V)

Enclosing function entry is **U** (large frame, `add sp,#0xCC` epilogue at
`0x10021A0A`; init stores callbacks at `0x10021856–0x1002188E`). Per block
`r6 = idx`, `hdr = 0x1003A564(ctx, idx)`, dispatch on `hdr[3]`:

| type | path (V) |
|---|---|
| `3D/7D/BD` | `0x10021BC0`: part=`0x1003A468`; `0x10035588` normalise; if out2==0 → type_writer(`0x39`); elif seq matches partition stream → if type≠`3D` type_writer(`0x3D`), count++ |
| `39` | `0x10021B4A`: normalise; out2!=0 → `0x10021C30` seq-check → maybe `0x1003A396(1)` |
| `21/29/31` | `0x10021C32` meta: normalise; out2==0 → type_writer(`0x21`) if not already, meta_count++, record first meta idx; out2!=0 → `0x1003A396(1)` |
| `FE` | `0x10021C82` extended path (seq vs partition stream, `0x100288A4`, direct ops+0x10 prog) (**S** details) |
| `FD` | `0x10021BAE`: if seq ≤ `1<<20` → `0x1003A396(1)` at `0x10021C76`; else valid-add |
| `00` | `0x10021BAC` → `0x1003A396(1)` (erase/invalidate) |
| `FF` | `0x10021BAC` fallthrough in scan; pre-scan at `0x10021AFA` counts/handles FF blocks separately (**U** exact pre-scan purpose) |
| other | `0x10021C2C` → `0x10021DB4`: `0x1003A396(1)`, invalid_count++ |

Loop tail `0x10021DC4`: `idx++`, bound = `field_load(ctx+0xB4)` (block count).
After loop (`0x10021DD2`): if invalid_count≤1 && meta_count≤1 && seq checks
pass && `[sp+0xC8]` flag clear → **call GC `0x100259DA(ctx,0,0,0)`**
(`0x10021E0E`, V). Then zero counters, `field_store(0,ctx+0xE2)`,
`field_store(0,ctx+0xE6)`, `field_store(-1,ctx+0xC6)`, fall into repair loop.

### 3.3 Repair/build loop — `0x10021E50` (V, with corrections)

Outer: partitions (bound via `field_load([sp+0x98])`-style ctx fields);
inner per block `[sp+0x24]`: clear state arrays
`((u16*)field_load(ctx+0x10))[idx*2]=0`, `((u16*)field_load(ctx+0xC))[idx*2]=0`;
dispatch:

- `3D` → `0x10021EFC`: field_store(counter), then `0x10025798(ctx,idx,0x3D,sp+0x20)`
- `7D/BD` → `0x10021EF2`: type_writer(`0x3D`) first, then as `3D` (**correction**
  to SD_RESEARCH: downgrade via type-writer, not pass-through)
- `21/39` → `0x10025798(ctx,idx,0x39,sp+0x20)`
- `29/31` → type_writer(`0x21`), then `0x10025798(...,0x39,...)`
- `FD` → `0x10021EC2`: merge seq words via field_load/store on
  `ctx+0xA6`-partition stream entries (no direct NOR prog here — **correction**)
- `FF` → `0x10021EA6`: field_stores, then `0x10029CD4(ctx)` claim-block
  (progs new seq word + type `FD`, updates counters) (**correction**:
  not "word-program veneer rebuild")
- other → return `-25` (`0x10021F20`: `movs #0x18; mvns`) error exit

`0x10025798` (entry processor, **S** summary): per entry of the block,
top-byte state machine; valid `C0` entries checked against
`field_load(ctx+0xF6)<<shift` partition lsec bound; increments
`ctx+0xC` halfword count and `ctx+0xE2`; intermediate states
(`CC/C4/C8/E0`) prog byte `0xC0` via `0x1003A584`; `FF/00` handled via
`0x10038B34`. Exact per-state semantics **U**.

### 3.4 Normalisation — `0x10035588` (V structure, U transition table)

```c
// r0=ctx, r1=idx, r2=out*  (out = {u32 a,b,c} zeroed at entry)
hdr = read_header(ctx, idx); part = 0x1003A468(ctx, idx);
n = load(ctx + 0xA6 + part*4) ??? via veneer at 0x100355BC  // stream count
for (i = n-1; i >= 0 && invalid_count < 2; i--) {
    ebyte = hdr[7 + i*4];                    // entry top byte
    switch (ebyte) {                         // observed prog writes (1B via 0x1003A584 to entry+3):
      case 0xC0: skip; break;
      case 0xCC: prog(0xCC); count_b++; break;              // 0x100356FE (from 0xEC)
      case 0xC8: prog(0xFC); prog(0x3C); prog(0xC3); prog(0x00); count_b++; break; // 0x10035682
      case 0xCF: prog(0xCF); prog(0xC3); prog(0x00); count_b++; break;             // 0x10035696
      case 0x38: prog(0x38); break;
      case 0xB8: prog(0x38); break;                          // 0x100356F0
      case 0x3C/0x78/0x80: prog(0x3C or 0x00 ...); break;    // 0x10035710-0x10035764
      default: prog(0xC0); break;                            // 0x100356E8
    }
}
// tail: if (overflow_flag || count>1 || (count==1 && type>0x3D))
//            scan 0x7F entries for non-FF top bytes; if any && type>0x3D:
            ftl_erase_block(ctx, idx, 1); return 0;          // 0x100357C6
return 1;
```

Note: consecutive progs `FC→3C→C3→00` to the same byte cannot all be NOR
bit-clears — either they target different entries (branch-dependent `r5`)
or the ops prog fn buffers in RAM. Exact semantics **U**; prog values/addresses **V**.

### 3.5 GC — `0x100259DA` (V with corrections)

```c
// r0=ctx, r1=r2=r3=0 from mount caller
lock_or_seq(ctx);                                  // 0x1003ADA0
for (part = 0; load(ctx+0x78) > part; part++) {
  for (blk = 0; load(ctx+0x58+part*4) > blk; blk++) {
    idx = partition_block_global(...);             // via 0x1003A468 bounds
    hdr = read_header(ctx, idx);
    any = any entry[0..6] != 0xFFFFFFFF;           // adds #1; bne -> erase path @0x10025A2C
    if (any) ftl_erase_block(ctx, idx, 1);         // 0x1003A396 mode=1
    // then rewrite header word with new type stage:
    type = (idx == 0) ? 0x3D : 0xFD;               // cmp r6,#0 @0x10025A5E
    stack_word[3] = type;
    prog(ctx, hdr, stack_word_ptr, 4);             // 0x1003A584, 4 bytes @0x10025A70
  }
}
unlock(ctx);                                       // 0x1003AD78
return 0;
```

**Correction:** GC does not merely "pick a free block" — it erases
in-use blocks (any non-FF entry) and restamps their type to `FD`
(`3D` for block 0). `0x1003ADA0/AD78` are lock/unlock pairs (veneer-gated
RAM flag helpers, same pattern as DAL `0x100BB632/668`).

### 3.6 Claim/allocate — `0x10029CD4` (V, supporting)

Computes next seq (`field_load(ctx+0xCA)` rotate/add/mask `0x00FFFFFE`),
progs 4-byte seq word to hdr+0 and 1-byte `FD` to hdr+3 (both via
`0x1003A584`), updates `ctx+0xE2`, partition stream at `ctx+0xA6+part*4`,
and `ctx+0xC/0x10` halfword arrays. This is the "allocate free block"
primitive used by repair-FF and the write path.

---

## 4. NVRAM LID defaults + MP0C_003

### 4.1 LID defaults table (V structure)

`0x100C13B0–0x100C2110`, **107 records × 0x20 B**:

```
+0x00 u32 field00   (category-ish: 0x0000 / 0x1000 / 0x1400 / 0x2000 / 0x0104 ... S)
+0x04 u16 field04   (flags-ish: 0x0000,0x0004,0x0006,0x0080,0x0090,0x2000,0x2001 ... S)
+0x06 char name[10] "MMMM\0NNN\0\0"   (4-char LID name + 3-digit version)
+0x10 u32 field10   (0 in all sampled records; kept raw in CSV)
+0x14 u16 LID_ID    (V: MP33_004=79, MP0C_003=182, MP0B_001=162, MT06_002=17)
+0x16 u16 field16   (small ints, version/subcount-ish; raw in CSV)
+0x18 u32 field18   (size candidate: defaults/total size; U exact semantics)
+0x1C u32 DEFAULTS_PTR (RAM sec-main addr, Thumb-bit variants 0xF036xxxx;
                        one outlier MPCP_000 -> 0xF0287B59)
```

Last record `CA00_000` at `0x100C20F0`: fields at +0x14.. are trailer-like
bytes (`00 44 4E 45…`) — flagged in CSV, semantics **U** (possible table
terminator/padding overlap). Full machine-readable dump: `nvram_lids.csv`
(107 rows: lid, name, all raw fields, FTL path/size if present, backup
payload size + sha256[:16] where available).

`field18` vs actuals (honest **U**): e.g. MT06_002 field18=664 vs file 666;
MP0C_003 field18=40 vs verified pitch 44 (below); MP1K_001 field18=520,
field16=20, file 10440. No single-field identity holds across all rows —
field18 is the best "size" candidate per task framing, field04 behaves
like flags. Both are preserved raw in the CSV.

Defaults pointers point into RAM sec-main (`0xF036xxxx`), whose plaintext
is the still-compressed chunk1 — **no default blobs can be hashed from
primary.bin for those rows (U)**. The plaintext defaults that *do* exist
are the backup pool (below).

### 4.2 Backup pool (`0x2FE000–0x300000`, V) — hash source for 24 LIDs

Format (verified by sequential parse to a clean end at `0x2FF787`):
`u16 magic 0x1234` once at pool start, then entries back-to-back:
`name[4] + size u32 + ver[4] "NNN:" + payload[size-4]`.
Payload length equals the FTL file size for every matching name
(MT1F 130, MT05 262, MT06–09 666, … CA00 6). 24 entries:
MT1F, MT05–MT09, MT0I–MT0Q, MT1V, MP09, MPA2, MPA8, MP0B, ST33, MT6Y,
MT00, CA00. Payload sha256[:16] per entry is in `nvram_lids.csv`
(e.g. MT1F_000 `97216da93c06dde8`). ST33 entry (378 B payload) covers
both `ST33A004`/`ST33B004` files (380 B each = payload + 2 B header, S).

### 4.3 MP0C_003 structure (structure/hash only)

- FTL file `NVRAM/NVD_DATA/MP0C_003`, first cluster 108, flash off
  `0x2D1A00`, **44000 B**, full-file sha256[:16] = `d18173b87fc84b12`.
- LID table: LID **182**, field04=0x90, field16=2, field18=40,
  defaults_ptr `0xF03697FF`. No backup-pool entry (defaults hash **U**).
- **Record pitch 44 B × 1000 records (V)** from nonzero-run offsets:
  repeating single-byte marker at record+42 (offsets 42, 86, 130, …),
  data run starting at record+2. Last nonzero byte at offset 43999
  (= record 999, +43).
- Header: bytes +0..+17 are a 9-char UTF-16LE text identifier
  (even offsets nonzero, odd zero — pattern only; string not reproduced
  here beyond structure), +18..+41 zero in record 0. Records 1..999:
  +0..+1 zero, +2.. variable-length data, +42 flag byte (nonzero),
  +43 zero except final record.
- Semantics of the +42 flag and +2 data payloads: **U** (not decoded;
  per privacy constraint contents were not inspected beyond offsets).

---

## 5. FTL logical volume inventory (`dump.bin`, V)

Replica reader (mirrors `hal/nor.c:ftl_build_map` + FAT12 walk):
75 physical 4 KiB slots `0x2B5000–0x300000` = **73 FTL blocks**
(`0x39`×65, `0x3D`×1 @`0x2C7000` GC remnant seq=311, `0xFD`×7 with all-FF
entries @`0x2D8000,0x2D9000,0x2E0000,0x2E2000,0x2E8000,0x2ED000,0x2EF000`)
+ backup pool blocks 73–74. **445 valid logical sectors** (0–464),
29 unmapped (root sectors 6–11 unused tail, scattered stale clusters,
465–473 erased tail). BPB at logical 1: 512 B/sector, spc=1, rsv=1,
1 FAT ×2 sectors, 128 root entries (8 sectors: logical 4–11, only 4–5
mapped), data from logical 12, hidden=1.

Full list (names/sizes/first-cluster flash offsets only): **`ftl_files.csv`**
(63 rows incl. dirs, `./..` excluded). Headline contents:

- Root: `@SMSSIMCUST` (8.3 alias `@SMSSI~1`, clus 417; two `.DAT`
  200 B/100 B — one first-cluster unmapped/stale), `@BT` (420;
  `DEVDB` 1082 B, `COD` 484 B), `NVRAM` (2), game logs (16 B ×3),
  two JPGs (7414 B @428, 5856 B @443).
- `NVRAM/NVD_IMEI`: `MP0B_001` 24 B, `ST33A004/ST33B004` 380 B ea.
- `NVRAM/CALIBRAT`: 20 files `MT1F_000` 130 B … `MPA8_000` 1354 B
  (MPA8 first sector unmapped in current generation).
- `NVRAM/NVD_CORE`: `MT00A000/MT00B000` 108 B ea., `CA00_000` 6 B.
- `NVRAM/NVD_DATA`: `PACKALID` 12037 B, `INFOALID` 1438 B, 20 LID files
  incl. `MP0C_003` 44000 B, `MP0H_006` 48000 B, `MPA3_001` 18600 B.
  Several files (`MP1K_001`, `MP1J_001`, `MT0Y_002`, `MP2A_001`,
  `MPCC_000`, `MPA8_000`) have first logical sectors unmapped — stale
  directory entries whose clusters were GC'd (FD blocks hold no entries,
  all FF — generations already erased).
- **`MP33_004` (BT LID79) is absent** from the inventory (V) — the BT
  params live in `@BT/DEVDB`+`COD` on this unit, or the LID file was
  never created. (Matches RESEARCH §17 open question; now answered: absent.)

---

## 6. Corrections to prior reports

| Prior claim | Verdict |
|---|---|
| SD_RESEARCH §5: read `0x1003A564` / byte-prog `0x1003A584` are NOR primitives | **Wrong layer**: FTL ops-table dispatches; raw SFI is BB DAL (§2.3) |
| SD_RESEARCH §5: word-program veneer `0x1000B058` | **Wrong**: field-store helper (SRAM veneer), never touches NOR |
| SD_RESEARCH §5.2: repair FF "reprograms merged seq via veneer" | **Wrong**: field stores + claim-block `0x10029CD4` (prog via `0x1003A584`) |
| SD_RESEARCH §5.2: repair 7D/BD "pass through" | **Incomplete**: type-writer downgrade to `3D` first (`0x10021EF2`) |
| SD_RESEARCH §5.2: GC "free-block policy (remnant @0x2C7000)" | **Incomplete**: GC erases in-use blocks, restamps `FD`/`3D` (§3.5) |
| SD_RESEARCH §5.1/STOCK §7: 75 blocks × 4 KiB | **Imprecise**: 73 FTL blocks + 2 backup-pool blocks (§5) |
| STOCK §7: types `FF→FD→7D/BD→3D→39` | **Incomplete**: `FE` path, `21/29/31` meta, `00` invalidated stage added (§3.2) |
| RESEARCH §17: "Does MP33_004 exist in device FTL?" | **Answered**: No (V) |
| STOCK §7: LID table 105 records | **Correction**: 107 records (`0x100C13B0–0x100C2110`) |
| STOCK §7: backup pool format | **Refined**: exact layout + 24 entries (§4.2) |

Verified-as-correct prior claims: block header layout, type meanings for
`39/3D/7D/BD/FD`, type-writer `0x10038EB4` mechanics, mount dispatch
addresses, GC/normalise/repair addresses, LID79=MP33_004.

---

## 7. Open items (U)

1. RAM ops-table bodies behind `[ctx+4]+0x0C/+0x14` (flash VAs unknowable
   from this image; bodies are SRAM-resident copies).
2. Exact config-table opcode bytes (runtime RAM struct; standard Winbond
   values are S only).
3. Entry top-byte transition table exact semantics (normalise multi-prog
   sequences, §3.4) and `0x10025798` per-state actions.
4. Mount pre-scan (`0x10021AFA`) purpose; enclosing mount/init entry VA.
5. `field18`/`field04` exact LID-table semantics; CA00 tail record.
6. MP0C_003 record payload/flag semantics (pitch/count V, meaning U).
7. Defaults blobs for the 83 LIDs without backup-pool entries (sec-main
   RAM pointers; chunk1 still compressed).

## 8. Reproduction

```sh
python3 /tmp/opencode/re2/ftl/work/build_csvs.py   # nvram_lids.csv, ftl_files.csv, backup hashes
python3 /tmp/opencode/re2/ftl/work/ftl_read.py     # FTL map + inventory + MP0C structure stats
# disasm excerpts: work/mount_tail.txt, work/normalise.txt, work/bb_disasm.txt, work/ext_sfi_disasm.txt
# inputs: /tmp/opencode/re_work/primary_inventory/primary.bin (VA=file+0x1000A5B0),
#         /home/armevox/lava/dump.bin (VA=file+0x10000000)
```

All VAs above were verified by Capstone disassembly from the stated entry
points this pass (pool annotations use `((addr+4)&~3)+imm`).
