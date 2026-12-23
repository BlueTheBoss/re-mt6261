# Lava A3 (MT6261) — SD / File-System Reverse Engineering & Fix Specification

**Research started:** 2026-12-13 · **Current implementation status:** 2026-12-23 · **Scope:** SD-card support and
file reading/management (SD FAT + internal FTL/FAT12) on the custom firmware, derived
from the regenerated stock images (`primary.bin`, `alice2_decomp_translated.bin`,
`secmain.bin`). Disassembly evidence: `/tmp/opencode/re_work/sd_re/sd_disasm.txt`
(reproducer: `disasm_sd.py`, same dir). Confidence: **V** = verified in disassembly
this pass, **S** = strong evidence, **U** = still open.

> **Current-state note (2026-12-23):** implementation has moved beyond several early
> read-only/pending statements below. The owner confirms ordinary SD file writes work.
> Do not run `sdwtest`, raw-sector writes, or Format SD on the owner's non-spare card.
> The Files app supports file/folder rename, file delete, and empty-folder delete;
> non-empty folder deletion is rejected. Format SD is implemented but not currently
> hardware-verified. Historical reverse-engineering notes and dated probe results are
> retained as evidence, not current instructions to repeat a destructive probe.

---

## 1. Executive summary

Two separate filesystems exist on this device, and conflating them causes most confusion:

| | SD card (MSDC0) | Internal flash (FTL over SPI-NOR) |
|---|---|---|
| Controller | MSDC0 @`0xA0130000`, GDMA @`0xA0070000` | SFI SPI-NOR via XIP @`0x10000000` |
| Format | FAT32 (our reader); stock FS layer via VFILE/FTC/FMT tasks | Custom FTL → logical sectors → FAT12 volume |
| Current FW | **PIO + GDMA reads HW-verified**; ordinary file writes are owner-confirmed. Destructive probes and Format SD are not authorized on the connected non-spare card. | **Read-only FTL reader complete** (`nor_ftl_read_file`); internal FTL writes remain unimplemented. |
| Files UI | Subdirectory browsing; file/folder rename; file and empty-folder deletion; HEX whole file (u16 page); Reader sliding 4 KiB windows | Not browsable in UI (console only) |

The SD read path is complete: chain-walking streaming reads back the Files browser
(subdirectories), HEX inspector (whole file), and Reader (sliding 4 KiB windows). File
write support is implemented and owner-confirmed; avoid destructive tests on the
connected card. Internal FTL write support remains unimplemented.

---

## 2. MSDC0 hardware init — stock sequence (V, `0x1001063C` + divider `0x10011EE0`)

```c
void msdc0_init_stock(void) {
    *(u32*)0xA0130080 &= ~0x80;                       // MSDC_CLKACB_CFG bit7 clear
    field_set(0xA0130020, 0x50, 0xFF000000);          // SDC_CFG DTO field = 0x50<<24 (helper 0x10037248)
    *(u32*)0xA001010C |= 1;                           // CLK_CONDD bit0 (IOCFG+0xC)
    *(u32*)0xA0130000 &= ~0x18;                       // MSDC_CFG bits[4:3] clear
    ctx = *(void**)(0xF0057CA4 + 4);                  // MSDC ctx pointer (RAM)
    *(u32*)ctx = 0x17FFC;                             // ctx[0] = base clock/timeout seed (98300)
    divider_apply(0xF0);                              // slowest clock at init
}
void divider_apply(u32 want) {                        // 0x10011EE0
    if (!want) return;
    *(u32*)0xA0130020 &= ~(1<<16);                    // SDC_CFG bit16 off during change
    u32 base = *(u32*)ctx;                            // ctx[0]
    u32 div  = div_helper(base + want - 1, want);     // ceil(base/want)-ish (helper 0x100336EC = divide)
    if (div <= 2) { *(u32*)(ctx+4) = base>>1; }
    else { u32 q = div>>2 rounded up; *(u32*)(ctx+4) = div_helper(base, q) … }
    field_set(0xA0130000, div<<8, 0xFF00);            // MSDC_CLKACB_CFG divider field
    *(u32*)0xA0130020 |= (1<<16);                     // SDC_CFG bit16 on
}
```

Our `sd_init()` already mirrors this (pinmux GPIO31–36, VMC LDO `PMU_VMC_CON0`, soft-reset,
74-clock pulse, CMD0/8/ACMD41/2/3/7, CMD16 for SDSC, divider auto-trial 32→2 by `0xAA55`
signature). Keep it; only the clock *target* differs (stock starts at divider `0xF0` then
the FS layer raises speed — our sig-verified trial is safer).

## 3. Command construction — the ctx builder `0x10011D20` (V)

Stock SD commands are **not** built by writing `SDC_CMD` directly. A ctx struct
(pointed to by `[0xF0057CA4+4]`, RAM) is filled first, then a generic send routine
consumes it. Fields written by the builder (arg0=cmd_index/arg, arg1=blklen-ish, arg2=flags):

| ctx off | Field | Builder logic |
|---|---|---|
| +0x00 | *(init)* | `0x17FFC` clock seed (init fn) |
| +0x04 | *(init)* | divider result (divider fn writes here) |
| +0x08 | length | `arg1<<2` (word-scaled transfer length) |
| +0x0C | timeout | `(arg1>>5)+0x32` if flags≠0 else `(arg1>>7)+0x32`; capped path via `0x10037CA8`/`0x1024DE5C` checks |
| +0x10 | byte flag | `0` (flags path) or `1` (plain path) |
| +0x14 | block size | capped: `min(arg1<<2, 0x7F<<9)` normally, `0x400` in card-type-1 mode |
| +0x1C | resp template | `0x10011EC9` (Thumb ptr) or `0` when single-block |
| +0x24 | **CMD word** | from template, except card-type==1 (`[ctx+0x46]==1`): cmdword=`0xED04`, arg2→`[ctx+0x48]` |
| +0x38/+0x39 (via +0x20 sub) | flags | resp/dma-ready bytes; DMA CON bit2 at `0xA0070000+(chan<<8)+0x14` set/cleared from `[ctx+0x3C]` chan byte and `[ctx+0x2B]` |
| +0x40/+0x46 | card state | `[ctx+0x40]` subfield, `[ctx+0x46]` card-type byte (1 = special SDIO-ish mode) |

DMA channel programming (in builder, `0x10011DCA–0x10011E06`): read chan byte
`[ctx+0x3C]`, compute GDMA reg block `0xA0070000 + (chan<<8)`, RMW `+0x14` (CON) bit2
(set or clear depending on `[ctx+0x2B]==1 && [ctx+0x38]==1`) — i.e. **the channel is
ctx-allocated, not fixed**, and CON is adjusted per-transfer. This is the most likely
reason our fixed chan-2 attempt timed out: wrong CON/chan pairing, not the FIFO timing
(RE2 E17 corrects this: stock does *no* pre-arm FIFO clear, and its reset toggles bit1;
our pre-arm `msdc_clear_fifo()` is one of the deltas to drop — see
`RE2_CONSOLIDATION.md` §3.4).

CMD template values (from our PIO path, stock templates @`0x10037FBC` builder family):
CMD17 single-block = `0x891` pattern (cmd | resp<<7 | DTYPE(1<<11) | start), BLKLEN in
`SDC_CFG+0x20` bits[11:0] — **never in SDC_CMD** (the original CMD17-hang bug).

## 4. GDMA — generic driver `0x10039DA4` (V, abstracted)

`0x10039DA4` is a *generic* DMA start helper (descriptor `r4`: `+0` type 2/3/4, `+8` sub-ctx
with src/dst/len words), not MSDC-specific. Verified semantics our `sd_read_sector_dma_ex`
already mirrors: wait channel idle by status bits `1<<((chan-1)*2)` at `0xA0070000`,
program dest/count/CON/start (`+0x2C/+0x10/+0x14/+0x18` block offsets), start bit `0x8000`,
poll done bit clear (50 ms GPT4 in ours), DATSTA error checks. Stock MSDC wraps it with
`DMAEN` (bit17) + FIFO clear + CMD17 sequencing.

**To promote DMA (HW-gated):** run `sddma <lba> <chan> <ctrl>` chan/ctrl sweep
(channels 1–16, CON values around stock `0x16`) until `match=1` vs PIO FNV; then transcribe
the ctx field defaults from `0x10011D20` caller (`0x1000EC24`) to fix our chan/ctrl choice
in code instead of console-guessing. Until then PIO stays production (verified).

---

## 5. Internal FTL — format and write protocol (V)

Region `0x2B5000–0x2FE000`: **73 FTL blocks × 4 KiB** (+2 backup/LID-pool
blocks at `0x2FE000–0x300000`; RE2 E3), 512 B logical sectors, 7 data sectors/block.

### 5.1 Block header (32 B at block base)

```
+0x00 u16 seq/generation     +0x02 u8 ?           +0x03 u8 TYPE
+0x04 u32 entries[7]         ('0xC0xxxxxx' = logical sector valid, low16 = lsec)
+0x20.. data sectors (7 × 512 B, types permitting)
```

Our reader (`ftl_build_map`) already implements exactly this (newest seq wins per lsec).

### 5.2 Type-byte stages (mount dispatch `0x10021B20`, repair `0x10021E50` — V)

Type byte @+3 is a **commit-stage marker**, advanced by single-byte NOR programs
(writer `0x10038EB4`: copy hdr, set byte3=arg, program 1 byte at block+3 via `0x1003A584`):

| Type | Meaning (mount/repair dispatch) |
|---|---|
| `0xFF` | erased/free (NOR untouched) |
| `0x39` | forming/incomplete → normalisation `0x10035588` decides keep/repair |
| `0x3D` | written (valid data) |
| `0x7D` | written, next stage (valid) |
| `0xBD` | committed/valid (reader accepts `39/3D/7D/BD`) |
| `0xFD` | invalid/GC'd (repair zeroes its entries) |
| `0x21/0x29/0x31` | FTL meta blocks (mount routes to meta handling @`0x10021C32`) |

Repair (`0x10021E50`): for `0xFF` blocks it **reprograms merged seq/word data**
(word-program veneer `0x1000B058`) to rebuild headers; for `0xFD` it clears entry words;
`0x3D/7D/BD` pass through; `0x21/29/31/39` go to meta/normalise paths.
Mount (`0x10021B20` loop): read hdr via `0x1003A564`, dispatch on type as above,
`0x39` → normalisation (`0x10035588`: seq-generation dedup across blocks) →
rebuild logical map. GC (`0x100259DA`, 190 B): free-block policy (remnant @`0x2C7000`).

NOR primitives (for the future SFI write driver) — RE2-corrected (`RE2_CONSOLIDATION.md`
E1/E2): `0x1003A564/584` are FTL ops-table dispatches, not raw NOR primitives; the raw
path is DAL `0x100BBxxx`. Erase wrapper found: FTL `0x1003A396` → DAL `0x100BBA34`,
range driver `0x100BBA80` (4K/32K/64K), SFI primitives `0x100BBD7A/D3C/404`; the EF7016
DFCONFIG is extracted (`DIRECT=0xEB0B57F0`, DeviceID `0x001670EF`). **Writes are safe by
construction only within the settings pool until the erase/program probe is HW-proven
from SRAM** — our `nor.c` correctly refuses (`-1`) today.

### 5.3 Logical volume

FAT12 BPB at logical sector 1 (hidden=1): `bps=512`, root dir, FAT chains of 12-bit entries
(`ftl_fat12_next` in our reader mirrors stock semantics). Logical files include
`@BT`, `@SMSSIMCUST` (SMS), `NVRAM/` records (LID-addressed, e.g. `MP33_004` = BT LID79),
games/photos dirs. Phonebook/SMS stores (`MP0C_003`, 44,000 B) semantics still UNKNOWN (U).

---

## 6. Stock FS layer (S/U)

Created tasks `VFILE, FTC, FMT` + `AUDIO/MED` consumers (§3.1 RESEARCH). No plaintext
`FS_Open`-style API names exist in any corpus (functions reached via KAL messages and
veneer dispatch — the ALICE_2 file-manager UI plus MED media parsing sit on top).
SD presence strings `+MSDC: 1` / `+MSDC: 0` in ALICE_2 (card-detect status for engineer AT).
File-manager *operations* in stock UI (browse/play/copy) were not transcribed — for our
purposes the FAT12/FAT32 on-disk formats (standard) + FTL protocol (§5) are the contract;
stock UI behavior is not required for file-management completeness.

---

## 7. Current custom-FW state (2026-12-13, in-tree)

### SD/FAT32 (`hal/sd.c` 633 lines, `hal/sd.h`)

- PIO sector reads are the fallback; aligned mounted reads use GDMA ch2. PIO and GDMA
  results were HW-verified; `sddma` remains a comparison probe (§4).
- `parse_fat32`: MBR (4 slots, first nonzero wins, no type check) or VBR; BPB validation
  (bps=512, spc≠0, FAT32-only: `fatsz16==0 && fatsz32≠0`, root_clu≥2); root dir **first
  sector only**, ≤12 files (`SD_MAX_ROOT_FILES`), 8.3 or assembled LFN names
  (volume/deleted entries skipped).
- `sd_read_file_head(idx, buf512)`: first sector of first cluster only. **No FAT chain
  walking** — files >512 B are truncated in every consumer.
- Reads are GPT4-timeboxed; init failures power down cleanly (no IOCON brute-force leftovers).
- Console: `sdinfo`, `sdls`, `sdsec <lba>`, `sdfile <idx>`, `sddma <lba> [chan] [ctrl]`.

### Files UI (`services/ui_shell.c`)

- **Files scene:** per-depth path (`/SD/...`), 7 visible rows, directory/type tags and
  size; directories push another Files scene with their own listing; files → HEX
  inspector. File and folder rename work; file deletion works; empty-folder deletion
  works and non-empty folders are rejected.
- **HEX inspector:** 4 KiB window read from the file's FAT chain on demand, paged by a
  u16 cursor (whole file up to 2 MiB; raw sector-0 mode keeps 16 pages).
- **Reader scene:** root `.TXT` filter, slides 4 KiB windows through the whole file,
  word-wrap + scroll + footer window/size.
- Write path: the sheet's **Delete** (confirmed) removes a file and frees its chain,
  **Rename** (confirmed, via the TEXT prompt) updates a file or directory entry, and
  **Save Log** (confirmed) creates/replaces `LOG.TXT`. Settings **Format SD** is present
  but intentionally not exercised on the non-spare card. No copy/mkdir or internal
  storage browsing.
- Simulator stubs mirror the fake-SD contract (mounted, 5 root entries incl. an AUDIO
  directory), implement the range-read API and a writable store, so browser/HEX/Reader
  and write-path UI flows are exercised by the current 110-shot run.

### Internal FTL reader (`hal/nor.c`)

- Read-only, complete path walk (§5.1/5.3), host-verified vs `dump.bin`; on-device via
  `nor`/`btnvr` console. Internal FTL writes remain unimplemented. NOR-backed settings
  persistence is a separate, hardware-verified A/B pool at `0x1FC000–0x200000`;
  it does not modify the internal FTL data area.

---

## 8. Implementation specification — completing SD/file support

The original priority list below is updated to match the current repository state:

1. **Offset-based reads for the remaining UI consumers (Reader, HEX). DONE.** The HAL
   chain walk (`sd_fat_next_clus`, `sd_open_path`, `sd_read_next_sector`,
   `sd_seek_sector`, `sd_read_clus_range`) backs the WAV player, Hex pages, Reader
   windows, and nested Files listings. Simulator coverage includes multi-sector files.
2. **Deeper polish.** DONE: directory descent (per-depth listing/path in `ui_shell.c`),
   LFN assembly (`hal/fat_lfn.h`, checksum-validated, host test `make -C firmware
   test-lfn`) and full directory cluster-chain walking (`sd_dir_walk`). Remaining:
   non-ASCII LFN translation (currently degrades to `?`), and a root cluster-chain walk
   in the internal FTL reader (sd.c's SD path is complete).
3. **DMA promotion. DONE.** Aligned mounted reads use GDMA ch2 with PIO fallback;
   `sddma` comparison passes.
4. **SD writes. IMPLEMENTED; ordinary writes owner-confirmed.** CMD24 single-block PIO
   (`sd_write_sector`), FAT allocation/free kept coherent with the read cache
   (`sd_alloc_cluster`/`sd_free_chain`), directory entry create/update/delete
   (`sd_create_file`/`sd_delete_file`/`sd_rename`) and a quick FAT32 format
   (`sd_format`: VBR + zeroed FAT + root cluster, MBR kept). UI mutations use
   confirmation where appropriate. The connected card is not spare; do not run another
   destructive write probe or Format SD. Still open: mkdir/copy and FAT12/16.
5. **NOR erase/program for settings. DONE and HW-proven.** Settings writes use the
   protected A/B pool at `0x1FC000–0x200000`; this does not implement FTL writes. RE2
   supplied the pieces:
   erase wrapper `0x1003A396` → DAL `0x100BBA34` (range driver `0x100BBA80`, SFI
   primitives `0x100BBD7A/D3C/404`) and the EF7016 DFCONFIG (`DIRECT=0xEB0B57F0`,
   DeviceID `0x001670EF`; `re2/bromsfi/ef7016_dfconfig.c`).
6. **FTL writes.** Implement stage protocol (§5.2): pick free block (`0xFF`), program
   header+data, advance type `0x39→0x3D→0x7D→0xBD` via byte programs, invalidate old
   seq copies by `0xFD` marking; GC per `0x100259DA` policy. Only after (5) is HW-proven.
7. **File-management UI. IMPLEMENTED for SD.** Files supports type routing, Hex/Reader,
   file/folder rename, file delete, empty-folder delete, properties, and Save Log. Internal
   FTL browsing still needs a list API mirroring the §5.3 walk.

### HW test protocol (existing commands, no new code)

```text
sdinfo            -> present/mounted/err/files/sig/part/fat/data/spc
sdls              -> FILE idx name size clus dir   (cross-check vs card contents)
sdsec 0           -> sector 0 hex + FNV (MBR/VBR sanity)
sdfile <idx>      -> first-sector hex of root file idx
sddma <lba> [chan] [ctrl]  -> sweep chan 1..16 ctrl 0x16.., until match=1 (DMA promotion gate)
btnvr             -> MP33_004 len/fnv/nz (FTL reader live check, privacy-safe)
nor <off> <len>   -> raw NOR read window (FTL header spot-checks vs §5.1)
```

---

## 9. Function/address index (V)

| VA | Role |
|---|---|
| `0x1001063C` | MSDC0 init (CLKACB bit7 clear, DTO field, CLK_CONDD, ctx seed, divider `0xF0`) |
| `0x10011D20` | MSDC ctx command builder (cmdword/timeout/blklen/DMA-CON fields, §3) |
| `0x10011EE0` | MSDC divider apply (SDC_CFG bit16 toggle, field-set divider) |
| `0x10039DA4` | generic GDMA start helper (descriptor types 2/3/4, done-bit `1<<((chan-1)*2)`) |
| `0x10037248` | PMU/MSDC field setter (`(base, value, mask)` RMW helper) |
| `0x10021B20` | FTL mount scan (type dispatch, §5.2) |
| `0x10021E50` | FTL repair (FF/FD block reprogramming) |
| `0x10035588` | FTL normalisation (seq dedup for `0x39` blocks) |
| `0x10038EB4` | FTL type writer (1-byte type program @block+3) |
| `0x100259DA` | FTL garbage collection |
| `0x1003A564` / `0x1003A584` | FTL ops-table dispatches (RE2 E1; raw NOR path is DAL `0x100BBxxx`) |
| `0x1003A396` → `0x100BBA34` | NOR erase wrapper → DAL range driver (RE2) |
| ctx `0xF0057CA4` | MSDC ctx pointer cell (RAM); ctx[0]=clock seed, §3 fields |
| `sd_write_sector` (new) | CMD24 single-block PIO write (TX FIFO via `MSDC_STA.BF`, `DATSTA.BLKDONE`) |
| `sd_create_file` / `sd_delete_file` (new) | FAT allocation + directory-entry updates |

Unexplored: erase wrapper address; stock FS task message IDs (VFILE/FTC/FMT protocol);
ALICE_2 file-manager UI bodies; SD hot-swap/carding-detect IRQ path.

## 10. Reproduction

```sh
python3 /tmp/opencode/re_work/sd_re/disasm_sd.py > /tmp/opencode/re_work/sd_re/sd_disasm.txt
# inputs: primary.bin (primary_inventory/)
```

Cross-refs: `RESEARCH.md` §3.3 (transcription priorities), §6 (SD bullet), §7 (FTL summary);
`AUDIO_RESEARCH.md` §8 (streaming consumer of the file API in §8.1 above).
