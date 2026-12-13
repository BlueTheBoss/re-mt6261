# BROM cross-check + SFI/EF7016 config + USBDL dispatcher (MT6261 / Lava A3)

Artifacts in this dir: `brom_diff.csv`, `ef7016_dfconfig.c`, `sfi_init_sites.csv`, `mt6261_BootROM_Source.s` (fetched).
Repo was read-only; all output here. Confidence: **V** = verified in binary bytes (addresses quoted); **S** = secondary source (Ruslan file, DZ09 tree, mtkclient config, in-repo host enum); **I** = inferred; **U** = unresolved.

Sources: `/home/armevox/lava/brom.bin` sha256 `7409a962…8d61` (64 KiB @VA `0xFFF00000`), `/tmp/opencode/sweep/MT6261_BOOTROM_ruslan.bin` sha256 `a1dd7fb4…5864`, `/home/armevox/lava/dump.bin` sha256 `104b5670…9c7e` (4 MiB), local inventory `/tmp/opencode/re_work/brom_boot/{functions.csv,NOTES.md,INVENTORY.md,disasm/}`, DZ09 at `/tmp/opencode/deep_research/DZ09/`. Tools: python3 + Capstone 5.0.7 (pool-resolved where quoted), grep.

## Premise corrections (load-bearing, read first)

1. **Ruslan's `.s` is not annotated and is truncated (V).** `mt6261_BootROM_Source.s` (422 KiB, 8660 lines) is a raw ARM-mode linear objdump from `0xFFF00000` ending at `0xFFF087FC`. It has no function labels/comments of its own, mis-decodes all Thumb code as ARM garbage, and **does not cover `0x8800–0xFFFF` at all** — so his `.s` cannot validate the diff region; the binary does.
2. **EF7016 DeviceID is `0x001670EF`, not `0x001760EF` (V).** Stock JEDEC bytes are `EF 70 16`; DZ09 `SF_DevReadID` packs byte0 into the LSB, giving `0x001670EF`. `0x001760EF` would be bytes `EF 60 17`. Cross-check: DZ09's GD25LQ64 entry `0x001760C8` = bytes `C8 60 17` LE — same packing rule.
3. **mtkclient `cmd_handler=0x700061F6` does not literally equal the BROM VA `0xFFF061F6` (V/S).** The file-offset identity (`0x61F6`) holds and the function there is the dispatcher; the `0x7000xxxx` form is mtkclient's alias convention (its `ctrl_buffer`/`send_ptr` are also `0x7000xxxx` SRAM addrs). Mechanism by which its payload reaches `0xFFF061F6` is **U** (not needed to use the offset).

---

## Task A — BROM cross-check Lava vs Ruslan

### A.1 Exact diff (V)

Hashes match the task statement. Both files 65536 B. **Exactly 30 bytes differ**, every one at a 1 KiB boundary in `0x8800–0xFC00`, byte0 of the aligned word `0xFFF05889` (Lava) vs `0xFFF05875` (Ruslan). Full table: `brom_diff.csv` (offset, lava_byte, ruslan_byte, both words). Offsets:

```
0x8800 0x8C00 0x9000 0x9400 0x9800 0x9C00 0xA000 0xA400 0xA800 0xAC00
0xB000 0xB400 0xB800 0xBC00 0xC000 0xC400 0xC800 0xCC00 0xD000 0xD400
0xD800 0xDC00 0xE000 0xE400 0xE800 0xEC00 0xF000 0xF400 0xF800 0xFC00
```
All other 65506 bytes identical, including the entire code+tables area `0x0000–0x87FF`.

### A.2 What those words are (V for structure, I/U for cause)

The region `0x8800–0xFFFF` (30 KiB) is a uniform fill: every word is `0xFFF05889` in Lava (7680 words) and in Ruslan except the 30 block-start words `0xFFF05875`. Before it: `0x8500–0x87FC` is `0xFFFFFFFF` fill (191 words, both). Real BROM content ends ≈`0x8500`; max inventoried BROM function start is `0xFFF07D64` (V, functions.csv); no function starts in the fill, and no aligned literal in the code area points into `0x8800–0xFFFF` (aligned-word hits there are Thumb `BL` instruction pairs such as `0xFFF5F7FF` and the `0xFFFFFFFF` fill/sentinel words). So the fill is **never executed or referenced** as far as any byte in either image shows (V).

The two values are Thumb pointers (odd) into the USB echo helpers just below the pointer table:
- `0xFFF05875` → `0xFFF05874`: `adds r3,r1; adds r1,r0; movs r2,#2; movs r0,#1; b 0xFFF057CC` — send **2** bytes (V, disasm `BROM_FFF05874_t.txt`).
- `0xFFF05889` → `0xFFF05888`: same shape with `movs r2,#4` — send **4** bytes (V, `BROM_FFF05888_t.txt`).

Both appear exactly once in the real area, in the ops/pointer table at file `0x8244` (`…5875`) and `0x824C` (`…5889`), surrounded by sibling helper pointers `0xFFF05789, 5843, 5857, 5861, 587F, 5889, 5893, 58D7` (V).

**Interpretation (I, with U on which side erred):** a designed table would not put a different pointer at the first word of each 1 KiB page and the same pointer everywhere else, and nothing references the region. The pattern (uniform fill + first-word-per-1KiB-block anomaly in exactly one dump) is characteristic of a **dump-transport artifact at 1 KiB block boundaries** — a stale/first word leaking into block-start slots — in one of the two dumps. Which dump's block-start words are silicon-true cannot be decided from these two files alone (**U**); functionally it does not matter because the region is dead fill. Do not "fix" either file from the other at these offsets without a third dump.

### A.3 Proximity to the second boundary table @0x81EC (V)

`0x81EC` is `0x614` bytes before the fill starts (`0x8800`) and is **identical in both dumps**: `7000B000 7000B000 78000000 FFF0643B FFF06413 FFF07470 FFF07494 FFF074D0 FFF074DC FFF07518 FFF07524 FFF07560 FFF07570 FFF075B0 FFF075DC FFF00459 …` (V; local claim in `docs/reports/RESEARCH.md:79` / NOTES §1 agrees). The diffs begin only after the `0x8500` `FF`-fill, i.e. they are **not** in, and do not touch, the boundary/pointer tables. No proximity implication.

### A.4 Validation of Ruslan `.s` against local inventory (5 functions)

| # | Function (VA) | Local inventory (V) | Ruslan `.s` | Verdict |
|---|---|---|---|---|
| 1 | Reset stub `0xFFF0003C` (ARM) | zero regs, CPSR\|0xC0, sp from `*[0xFFF0812C]`, `BL 74A4/7D18/32E8`, `BLX 4EE8`, pools `FFF08130/812C/00038` (NOTES §1) | ARM decode byte-identical, same targets/pools (lines 40–75) | **Agree** (only correctly-decoded kind in his file) |
| 2 | SHA-1 init `0xFFF0485C` (Thumb) | `push…`, state words from pools @`0xFFF049E0` (`67452301, EFCDAB89…`) (NOTES §0) | line 4639: `strvs r4,[r1],#2400` — ARM mis-decode of two Thumb halfwords | **Bytes agree, decode disagrees** — his `.s` cannot be used for Thumb functions |
| 3 | Boot wrapper `0xFFF04EE8` (Thumb) | `BL 00110; BL 0578E(0); BL 0532A` (NOTES §1–2) | line 5058: `<UNDEFINED> 0xf7fbb580` (the `push`+`bl` pair as one ARM word) | **Bytes agree, decode disagrees** |
| 4 | USBDL dispatcher `0xFFF061F6` (Thumb) | coherent cmd switch (Task C below) | ARM-linear garbage, e.g. bogus `blx 0xfff4410e` @`0xFFF06108` | **Bytes agree, decode disagrees** |
| 5 | Boundary/ptr table `0xFFF081EC` + echo-ptr table `0xFFF08244/824C` (data) | `7000B000,7000B000,78000000,FFF0643B…`; `FFF05875` @8244, `FFF05889` @824C | identical words (lines 8316–8342) | **Agree** |

Bottom line: Ruslan's **binary** is a valid independent copy of the same BROM (65506/65536 bytes equal, diffs confined to dead fill); his **`.s`** is an ARM-only linear dump truncated at `0xFFF087FC` and must not be trusted for Thumb code or for anything ≥`0x8800`.

---

## Task B — SFI/EF7016 config from stock code

### B.1 JEDEC identification — EF7016 is index 3 (V)

Stock JEDEC table: 6 entries × 10 B at EXT VA `0x10008678` (file `0x8678`), preceded by header `MMM\x01 4C 00 02 01 01 00 00 00 06 00 00 00` @`0x8668`; identical copy in MAUI @VA `0x1000A234` (header @`0x1000A224`). Entry format `[+0]=03 [+1]=IDlen=3 [+2..4]=ID bytes`:

| idx | ID bytes | word LE | chip class |
|---|---|---|---|
| 0 | C2 25 36 | 0x003625C2 | Macronix |
| 1 | EF 40 16 | 0x001640EF | Winbond W25Q-class |
| 2 | C2 20 16 | 0x001620C2 | Macronix |
| **3** | **EF 70 16** | **`0x001670EF`** | **Winbond EF7016 (Lava)** |
| 4 | C8 60 16 | 0x001660C8 | GigaDevice 32M |
| 5 | C2 25 38 | 0x003825C2 | Macronix |

Matcher `0x10005392` (veneer `0x100094DC`→word `0x10005393`): cached signed-halfword index in SRAM global (pool @`0x100053E8`); else JEDEC read via `0x10005338` — tries cmd **`0xAF`** first (accepts only if `0x10005304` finds it in the same table and byte ≠00/FF), else cmd **`0x9F`**, 3 bytes stored as `u16[3]`; then bytewise compare against entries 0..5 (stride `0x0A`, len `[entry+1]`). Pool for table @`0x100053E4`=`0x10008678` (V).

### B.2 SFI configurator and the COMBO table (V)

Configurator `EXT 0x10008B80` (called by `0x10008C2A`):
1. `SFIO_CFG0/1/2 @0xA0010600` (pool @`0x10008C7C`) `&= 0xFFCFFFcf` (pool @`0x10008C80`) — pins to high-Z-ish before ID read.
2. Conditional non-SFI adjust if `([0xA0110000]>>29)==2`: clear `0x3F<<13` in `[0xA0020B00+0x10/+0x30]`; `[0xA0020800+0x10] = (old & (3<<20)) | 0xFF8FFFFF` (pools @`0x10008C84/88/8C/90`). Bases are `A002xxxx`, **not** SFI regs (V).
3. `idx = BLX 0x100094DC` → chip index; store to `[0x700061FC]` (pool @`0x10008C94`); hang if `<0`.
4. `entry = 0x70005F74 + idx*0x68` (pool @`0x10008C98`; `muls 0x68` @`0x10008BD6`). SRAM table staged by EXT scatter seg1: copy flash `0x10009A5C → 0x70005F74`, len `0x288` (pools @`0x10007584/88/8C`, V).
5. `BL 0x100097EA(r0=0, r1=entry+0x40)` — execute init sequence **before** writing SFI regs.
6. Writes from `r4 = entry+0x18`: `+0x00←[r4]`, `+0x04←[r4+4]`, `+0x08←[r4+8]`, `+0x0C←[r4+0xC]`, `+0x24←[r4+0x10]`, `+0x28←[r4+0x14]` (SFI base pool @`0x10008C9C`=`0xA0140000`).
7. `SFIO_CFG0/1/2 = (cfg & 0xFFF8FFF8) | [r4+0x18]` (mask pool @`0x10008CA0`).

COMBO table @flash `0x10009A5C` (file `0x9A5C`): header `"COMBO_MEM_SFI\0\0\0"`, u32 `1`, u32 `6`, then 6×`0x68` entries. Entry-relative fields used above: `+0x18` MAC, `+0x1C` DIRECT, `+0x20` MISC, `+0x24` MISC2, `+0x28` DLY2, `+0x2C` DLY3, `+0x30` DRIVING, `+0x40` inline sequence (max ~0x20 B), `+0x60/+0x64` trailing MAC/DIRECT duplicates (unused by `0x10008B80` — presumably second-channel, U).

**EF7016 = idx3**, entry file `0x9B94`, config block VA `0x10009BAC` (V):

| field | value | DZ09 field decode (sfi.h) |
|---|---|---|
| MAC_CTL | `0x00010000` | bit16 RELEASE_MAC=1 |
| DIRECT_CTL | `0xEB0B57F0` | CMD1=`0xEB`, CMD2=`0x0B`, CMD1dummy=5, CMD2dummy=7, mode(7:4)=`0xF`, bits3–0=0 |
| MISC_CTL | `0x52F80000` | CS_EXT(31:28)=5, NO_RELOAD bit23=1, bits19–22=1111, SYNC_EN/BOOT_REMAP/REQ_IDLE=0, DEL_LATCH=0 |
| MISC_CTL2 | `0x00000001` | WRAP_ACC_EN=1 |
| DLY_CTL2 (SFI+0x24) | `0x00000000` | |
| DLY_CTL3 (SFI+0x28) | `0x24000024` | delay bytes 24h/00/00/24h |
| DRIVING | `0x00020002` | ORed into SFIO_CFG0/1/2 under `0xFFF8FFF8` mask |

Cross-validation (V): stock idx4 (GD C8 60 16) config is MAC `0x00010000`, DIRECT `0x0C0B5771`, MISC `0x52F80000`, MISC2 `1`, DLY2 `0`, DRIVING `0x00040004` — DIRECT/MAC/MISC2/DRIVING **identical** to DZ09's GD25LQ64 entry (`dflib.c:29-31`: `0x00010000, 0x0C0B5771, 0x52F80210, 1, 0, 0x13000013, 0x00040004`), differing only in MISC low bits and DLY3 (board timing). This confirms the stock↔DZ09 field alignment.

Two decoding warnings (**U**): (a) DIRECT mode field `0xF` for EF7016 vs `0x7` for EF4016/GD — `0xF` is not defined in DZ09's header (0/1/7 only); value above is stock-verbatim, semantics U. (b) Stock quad-mode indicator is **DIRECT_CTL bit31** (CMD1 MSB: `0xEB…` chips): EXT MAC-enable `0x100095D2` sets `MAC_SIO_SEL` iff bit31 set, and seq executor terminator restores bit0 from bit31. DZ09's header/`SFI_GetInterfaceMode` instead use bit0 `SFI_QPI_EN`. For EF7016 bit31=1/bit0=0 — the stock values work in stock firmware, so paste them verbatim; expect DZ09 to report the interface as SPI (mislabel only, unless DZ09 code branches on it — `SFI_MACEnable` would then skip SIO_SEL; flag for DZ09-side fix, do not change the stock value).

### B.3 Init sequences (V bytes, U on one payload)

Stock idx3 sequence @entry+0x40 (VA `0x10009BD4`), format `[type][len][payload…]` executed by `0x100097EA` (type1/2: clear DIRECT bit0 then send; type3: set bit0 then send; other: restore bit0 from saved bit31 and return; send = `0x1000978C` GPRAM pack + MAC):

```
[01][01][50]                        cmd 0x50
[01][03][01 02 02]                  cmd 0x01, data 02 02
[03][08][01 11 01 11 00 00 00 40]   cmd 0x01 + 7 bytes (verbatim)
[00] terminator
```
Interpretation (I): `50` = volatile-SR-write-enable; `01 02 02` = Write SR1=02, SR2=02 (QE bit); the 8-byte type3 payload beyond `01 11 01 11` is unclear (SR3/padding?) — **U**, transcribed verbatim in the deliverable. Note idx1 (EF4016) has the identical sequence; idx4 (GD) differs (`50`, `01 02 02`, `38`, type3 `C0 22`).

DZ09 mapping in `ef7016_dfconfig.c`: PreInit = type1 entries (`50`; `01 02 02`), PostInit = type3 entry — following the DZ09 GD precedent (stock GD type3 `C0 22` is DZ09's PostInit). DZ09 format `[len][cmd][data…]`; no per-entry quad toggle exists in DZ09 — **U** whether the type3 SR-write needs quad mode on EF7016.

### B.4 BROM/BL1/MAUI SFI sites and BROM direct-read (V)

Full list: `sfi_init_sites.csv`. Headlines:
- **BROM never writes DIRECT_CTL.** Its only SFI pools are `0xA0140000` @file `0x87C` and `0xA0140800` @`0x880`. All BROM SF traffic is MAC-mode: packer `0xFFF0078E` (GPRAM + `MAC_OUTL/INL`), enabler `0xFFF00728` (MAC_CTL bits3/4, poll MISC bit8), trigger/leave `0xFFF0076A` (`|=0xC`, poll WIP bits30/31) / `0xFFF00782` (`&=~0x1C`), pulse `0xFFF00868`. So BROM's "direct-read config" for EF7016 is **none** — direct (XIP) mode is configured later by EXT `0x10008B80` writing DIRECT=`0xEB0B57F0` (CMD1 `0xEB` quad-IO fast read, CMD2 `0x0B`, dummies 5/7). BL1 contains **no** `0xA014xxxx` literal in flash `0x800–0x2800`; its segment copy `0x70006F58` is plain memcpy.
- **BROM flash-read command path (brief):** dispatcher read cmds (below) → `0xFFF05AA8` (D1/A2/D0): recv addr+len via `0xFFF0598C`, range-check/dispatch via `0xFFF0592E → 0xFFF04FD0` (address-window ops; concrete SF target is the unresolved `[ctx]` ops callback, NOTES §5 — **U**), then echo data out in 2/4-byte units (`0xFFF05874/5888` via loops `0xFFF05B26/5B40`). Write cmds (D2/D3/D4) → `0xFFF0599E`: same addr/len + window check (`0xFFF04FD0` with `0x60` arg), then receive-and-store loops `0xFFF05A3A` (16-bit) / `0xFFF05A6C` (32-bit), echoing per the no-echo flag. BROM's own segment loader uses the same window layer (`0xFFF067B8/679A`).
- **MAUI** has SFI pool literals (`0xA0140040/0800/0000` @file `0xBB7F4, 0xBBBA8/C, 0xBC06C/78/7C`, VA `0x100BBxxx/0x100BCxxx`) but **no** config constants (`0xEB0B57F0`/`0x52F80000` occur only in EXT @`0x9Axx`, V) — MAUI reuses the EXT-staged SRAM table/ops (I).

### B.5 Deliverable config

`ef7016_dfconfig.c` — ready to paste into DZ09 `dflib.c` `DFConfigList[]` (host-gcc syntax-checked + run: `ID=001670EF … cap=4096KiB DIRECT=EB0B57F0`; `arm-none-eabi-gcc` in this env lacks system headers so the ARM check could not run — environment issue, not code). Fields not in the stock table are marked: PageSize 256, EraseSupport `BR_4K|BR_32K|BR_64K`, Address4Bytes=false (I, W25Q32-class standard; capacity 16384 pages×256 = 4 MiB is corroborated by JEDEC byte3 `0x16` sibling GD25Q32 entry + 4 MiB dump). DeviceName is a chosen label (S/I).

---

## Task C — USBDL dispatcher @ file offset 0x61F6

### C.1 mtkclient claim (S + V)

mtkclient `config/brom_config.py` MT6261 entry (S, fetched via search index): `cmd_handler=0x700061F6, ctrl_buffer=0x700041A8, send_ptr=(0x700044B0, 0x700058EC), damode=LEGACY, iot=True`. Local docs recorded the same (`docs/reports/DEEP_INTERNET_RESEARCH.md:143-146`, `INTERNET_SWEEP.md:118`).

**Verdict:** the mapping to BROM **file offset `0x61F6` is verified (V)**: bytes there decode (Thumb) as the dispatcher prologue `push {r4,lr}; BL 0xFFF061DC; BL 0xFFF05842` (recv cmd byte), its sole caller is the boot decision `0xFFF0532A` (file `0x532A`, NOTES §2/§4), and it is exactly a command-byte switch — i.e. a cmd_handler. The literal VA `0x700061F6` ≠ BROM VA `0xFFF061F6` (V); `0x700061F6` as an address lies in BL1's SRAM load area (`0x70006000+0x1F6`). Treat mtkclient's value as offset-with-`0x7000`&#8202;base alias; how its payload resolves the alias is U.

### C.2 Dispatcher pseudocode (V; names from in-repo `mediatek_flash/mtk_cmd.h`, S)

Entry `0xFFF061F6` (file `0x61F6`), entered from `0xFFF0532A` only when sync-wait `0xFFF00916` returns ≠0; `BL 0xFFF061DC` once (init call, role I), then loop. Helpers: `05842` = recv 1 byte; `05856(b,1)` = send/echo byte; `0182` = flush-ish epilogue called after DA/auth handlers.

```
BL 061DC()
loop:
  r4 = 05842()                       // cmd byte
  if r4 == 0xFF: 05856(0x05,1); goto loop        // GET_VERSION ping -> reply 5
  05856(r4,1)                        // echo cmd
  switch r4:
    0xDA (DOWNLOAD_DA?) : 05B6C(); 00182(); goto loop
    0xD4 WRITE32        : 0599E(0,1); goto loop  // 32-bit write, echo
    0xD2 WRITE16        : 0599E(1,1); goto loop
    0xD3 WRITE16_NO_ECHO: 0599E(1,0); goto loop
    0xD1 READ32         : 05AA8(0,0); goto loop
    0xA2 LEGACY_READ    : 05AA8(1,1); goto loop
    0xD0 READ16         : 05AA8(1,0); goto loop
    0xD5..0xD9 (table1 @0xFFF0625C, idx=r4-0xD5<5, target=0xFFF0625E+tbl[idx]*2):
        D5 JUMP_DA  -> 0xFFF0631A: BL 05CF2(); loop
        D6 JUMP_BL  -> 0xFFF06314: BL 05C06(); loop
        D7 SEND_DA  -> 0xFFF06320: BL 05DC4(); loop
        D8 GET_TARGET_CONFIG -> 0xFFF062C8: BL 05F62(); loop
        D9 SEND_EPP -> 0xFFF06326: BL 06154(); loop
    0xDB..0xE1 (table2 @0xFFF06278, idx=r4-0xDB<7, target=0xFFF06278+tbl[idx]*2):
        DB UART1_LOG_EN -> 0xFFF062F2: BL 06164(); BL 00182(); loop
        DC SET_BAUD     -> 0xFFF062FC: BL 0617E(); loop
        DD (no host enum) -> 0xFFF06302: BL 061C8(); loop
        DE, DF          -> 0xFFF06280: (no-op) loop
        E0 SEND_CERT    -> 0xFFF062D4: BL 05E8C(); BL 00182(); loop
        E1 GET_ME_ID    -> 0xFFF062CE: BL 05F40(); loop
    0xE2 SEND_AUTH      : 05EE6(); goto loop
    0xE3                : 05FB2(); goto loop
    0xE4                : 060A8(); goto loop
    0xE5                : 060B8(); 00182(); goto loop
    0xE6                : 06110(); goto loop
    default             : goto loop   // cmd already echoed, ignored
```
Table bytes (V): T1 @`0x625C` = `5E 5B 61 35 64`; T2 @`0x6278` = `3D 42 45 04 04 2E 2B`. Targets land in small trampoline blocks just past the inventoried dispatcher body (`owned_bytes=224` ends `0xFFF062D6`; trampolines `0xFFF062C8–0xFFF06326` are owned by neighbouring inventory rows) — all end `b 0xFFF061FC` (loop head). Correction to NOTES §4: its guessed handler list for `D5–D9` was wrong; the table-resolved targets above supersede it (V). DA-jump handoff for `simple_da` is `D5 → 05CF2` after payload staged by D7/D2/D4 writes (I/S per NOTES §4).

Read/write handler summary is in B.4. Echo helpers in the diff: `05888` (4-byte send) is used by `0598C` (u32 recv+echo), `05874` (2-byte) by status echoes in `0599E/05AA8`.

---

## Reproduce

```
sha256sum brom.bin /tmp/opencode/sweep/MT6261_BOOTROM_ruslan.bin
python3 -c "a=open('brom.bin','rb').read(); b=open('/tmp/opencode/sweep/MT6261_BOOTROM_ruslan.bin','rb').read(); print([hex(i) for i in range(len(a)) if a[i]!=b[i]])"
gcc -std=c99 -Wall -Wextra -fsyntax-only ef7016_dfconfig.c
```
(JEDEC/COMBO extraction: file offsets `0x8678` (EXT JEDEC), `0x9A5C` (COMBO, idx3 entry `0x9B94`), `0xA234` (MAUI JEDEC copy) in `dump.bin`; configurators EXT `0x10008B80`, seq executor `0x100097EA`, MAC send `0x1000978C`.)
