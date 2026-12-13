# Lava A3 (MT6261) — BT + Audio re-verification (RE2)

Date: 2026-12-13. Read-only on `/home/armevox/lava`; all output in `/tmp/opencode/re2/btaudio/`.
Prior work read: `docs/reports/RESEARCH.md` §9, `/tmp/opencode/re_work/bt_patch/AUDIT.md`+`HW_TEST.md`,
`docs/reports/AUDIO_RESEARCH.md` (full), `/tmp/opencode/re_work/audio_re/{disasm_audio.py,audio_disasm.txt}`.

Images (sha256):
- prim `/tmp/opencode/re_work/primary_inventory/primary.bin` `d05b9e56…7dc92`, VA=file_off+`0x1000A5B0`
- sec `/tmp/opencode/re_work/secmain_regen/secmain.bin` `9d303042…1546a32`, VA `0xF02684CC`+file_off
- alice `/tmp/opencode/re_work/alice2_islands/alice2_decomp_translated.bin`, VA `0x1024C800`+file_off
- dump `/home/armevox/lava/dump.bin` `104b5670…589c7e`, XIP `0x10000000`+flash_off

Method (V): (1) encoding-exact Thumb BL/BLX-immediate census at every 2-byte offset in all 3 stock
images (BL hw2 bit12=1; BLX imm10L<<2 — validated against capstone at known sites, e.g. tick-fn
BLX `0x103054FA→0x100440B0`, alice-init BLX `0x102B2F90→0x10037C40`); (2) ARM-mode BL scan as
cross-check only (high false-positive rate in Thumb data — not used for verdicts); (3) Thumb
LDR-literal encoding census (pool value per site); (4) raw dword search for VA and VA|1 forms;
(5) capstone 5.0.7 linear disassembly per function with pool annotation (`work/disarm.py`).
Limitation: register BLX (vtable/table dispatch) is not enumerable by (1) — covered for relevant
targets by (3)/(4). "No caller" below means no BL/BLX-imm and no VA/VA|1 dword hit.

Deliverables: `afe_clock_table.csv`, `bt_lid79_default.bin` (47 B), `bt_hci_script.bin` (35 B =
33 B entries + `FFFF` + 2 pad) + `bt_hci_script.csv`, `btaudio_sites.csv` (54 sites, all file offsets),
`work/` (disasms, `scan.py`, `gen.py`, `sites.py`). Every extracted constant below was recomputed
from file bytes this pass (offsets shown).

---

## TASK A — Bluetooth

### A1. Dead-code claim — verdict by layer

**Stock images: the monoliths do not exist; the work is live but indirect (V).**
There is no stock function corresponding to custom `bt_patch_download()`/`bt_hci_script_run()`.
Stock equivalents are split across ME-walker builders/checkers (§A3):

| Stock fn | VA | Direct BL/BLX-imm callers (all 3 images) | Other refs |
|---|---|---|---|
| BTIF init | prim `0x10028700` | **1**: `0x1002393E` (wrapper `0x10023938`) | pool ptrs in its own body |
| TX drain | prim `0x10030054` | **1**: CIRQ body `0x1002C244` | — |
| RX drain | prim `0x1002FFB0` | **1**: CIRQ body `0x1002C254` | — |
| CIRQ body/wrapper | prim `0x1002C20C`/`0x1002C270` | **0 / 0** | VA\|1 pools in init `@0x100287BC/C8`; registered via `0x1003ABEC`/`0x100409E4` |
| alice BT init | alice `0x102B2F50` (dec `0x66750`) | **0** | VA\|1 `@prim 0x100BF6FC` handler table |
| tick patch | alice `0x103054D8` | **2 BL**: init `0x102B2F96`, script builder `0x102BEB0A` | — |
| ME walker | alice `0x102CB478` | **1 BL**: thunk `0x102BE544` | thunk VA\|1 in prim handler table `@0x100BF704` |
| transport-start | alice `0x102CB518` | **0** | VA\|1 pool `@0x102BE604`; stored `[ctx+0xC]` by power-on fn `0x102BE54C` |
| builders ×12, checkers ×5 | alice `0x102BE60C…0x102BEFE1` | **0 / 0** | prim pair tables `0x100BD458` (13) + `0x100BD4C8` (11), file_off `0xB2EA8`/`0xB2F18` |

So "zero direct callers" is **true by design** for builders/checkers and **false** as a liveness
claim: transport-start BXs into builder0, the walker advances/repeats builders via `BLX r0`
(`[q+0x34]` cursor, entry size 8) with checker verdicts 0=advance / `0x13`=repeat / 2=wait
(walker `0x102CB478`, pools verified). The pair tables (file data, extracted in work notes) are:
13-table builders `725,6C9,66D,725,77D,ACD,84D,8F5,979,77D,60D,A2D,7D1` (hex suffixes, VA
`0x102BE6xx`) + `0,0` terminator `@0x100BD4C0`; 11-table (FCC4) = `725,C29(→checker F7D),77D,ACD,
84D,8F5,979,77D,60D,A2D,7D1` + terminator. All checker entries except pairs 1/5 share checker
`0x102BEFE1` (generic CC-match→repeat).

**Custom tree: audit-time claim correct, now superseded (V).** At AUDIT time `bt_patch_download`
(`btif.c:137`) and `bt_hci_script_run` (`btif.c:116`) had zero callers in `firmware/` (grep:
decl+def only). Current tree (e76… verified this pass): both are called from `main.c:1805`
(`bt_patch_download`, in `btpatch down|seq`) and `main.c:1838` (`bt_hci_script_run(params47)`),
with `bt_lid79_build_params` at `main.c:1835`. Residual gap that survives: custom script run is
still blind (no per-command event wait) whereas stock waits/repeats via checkers — A1 verdict
for stock must not be read as "custom sequence matches stock".

### A2. BTIF init sequence (prim `0x10028700`, file_off `0x1E150`, 0xA4 B) + drains

Register-level pseudocode (ctx base `S=0xF00946CC`; pools all verified):

```
r0 = call alice 0x102D4DC0            ; ctx getter (result arg for vtable call below)
[S+0x10]=r0; r0=[r0]; call (*r0)(); [S+0x14]=r0
[S+0x20]=[r0]; [S+0x24]=[r0+4]        ; ring handles from getter result
u16[0xA00B0000+0x04]=0                ; CTRL: all IRQ off
call 0x1002C1F0  -> [0xA0071014]=0x48010, [0xA0070F14]=0x10   ; GDMA ctrl preset
call 0x1002C1A4  -> [S+0x50]=16, [S+0x54]=15                  ; DMA ch TX16/RX15
[S+0x48]=0x1002C2B5, [S+0x4C]=0x1002C295                      ; completion fns (mod 0x55CB/0x55CC)
call 0x1002C1B4(r0=[S+0x20], r1=0x800, r2=[S+0x50]=16, r3=0)  ; GDMA: [ch+0x2C] instbyte, [+0x44]=0x800,[+0x40]=0x3F, len=[ch+0x10]=0x600
call 0x1002C1B4(r0=[S+0x24], r1=0xE00, r2=[S+0x54]=15, r3=1)  ; GDMA len=0x1C0
[0xA0070000+16<<8+0x18]=1<<15; [0xA0070000+15<<8+0x18]=1<<15 ; DMA start bits
[S+0x45]=1 (byte); [S+0x19]=1; u16[0xA00B0048]=1; [S+0x18]=1; u16[0xA00B004C]=1; u16[0xA00B004C]=3
u16 CTRL=0 again; u8[0xF0057970]=0
call 0x1003ABEC(r0=3, r1=0x1002C20D)          ; register CIRQ body
call 0x100409E4(r0=38, r1=0x1002C271, r2=adr) ; CIRQ38 register wrapper
call 0x10040998(38,0); read u16[0xA00B004C]; call 0x10040A28(38)
```
Notes: clock gates (`0xA200`/`|=0x44`/`[0xA0010328]=2`) are **not** in this fn — they belong to the
power path (alice `0x1032B3B4` called by power-on fn `0x102BE57A`; prim PD helper `0x1002394C`
with r1=1 writes `[0xA0010328]=2`, verified). Init ends CTRL=0 (RXIE/TXIE only armed by drains).

TX drain `0x10030054`: if STATUS bit6=0 → tail (ring-empty? CTRL=1 : return). Else compute TX-ring
occupancy via ring @`[0xF00946CC+0xC]`, cap burst at **1 byte** (occ>1 ⇒ send 1), loop: pop byte
(head advances mod cap), `strh byte,[0xA00B0000]`, timestamp `[ctx+4]=u16[0xA0020000]` per byte.
If ring empties: `CTRL=1` (TXIE off, RXIE on) and return.

RX drain `0x1002FFB0`: compute RX-ring free count via ring @`[0xF00946CC+8]`; loop while free>0
and STATUS bit0=1: `b=DATA`, timestamp as above, store `buf[tail]=b`, tail=(tail+1)%cap. Exit:
tail-call `[ctx+0x4C]` (the `0x1002C295` completion fn). CIRQ body `0x1002C20C` dispatches on
INTSTAT+0x08 low nibble: ev12→`0x1002FF84`+read `+0x4C`; ev2→TX drain or `0x10030020` (DMA-mode
TXIE-off) by flag bit `[0xF0057970+1]`; ev4→RX drain or `0x1002FF50` (DMA-mode RX stop) by same flag.

### A3. HCI script, params47, LID79, tick fn

**Script table (V): only copy is prim `0x10066F40` (file_off `0x5C990`, also in dump.bin at same
flash VA). Raw 33-B pattern search: prim 1 hit, alice 0, sec 0.** Alice locates it via pool
`0x10066F40 @0x102BEC0C` inside script builder `0x102BEACC`. Bytes + terminator in
`bt_hci_script.bin` (sha256 `2def58ab…276bf9`): entries (opcode,plen) = FC1A(6) FC7F(1) FC1B(1)
FC75(16) FC76(3) 0C0A(1) 0C26(2) FC72(1) FC79(6) FC7A(7) FC7D(2), then `FFFF`. **FC7D, not FC7C**
(stock prose typo confirmed again). Script checker `0x102BEF18` repeats the builder on CC-match
and advances index until `idx+1 >= uidivmod(33,3)=11` — count-driven, terminator unused as terminator.

**Params47 map (V, plens sum 46):** consumed sequentially from record bytes 0..45 (see
`bt_hci_script.csv` for per-entry slices of the default record):

| Bytes | Cmd | Default-record bytes (sec @0xF03697D0) |
|---|---|---|
| 0–1 | FC1A[0..1] | `00 66` → patched to `61 62` (0x6261 LE) |
| 2–5 | FC1A[2..5] | `00 00 00 00` → patched word (below) |
| 6 | FC7F(1) | `FF` |
| 7 | FC1B(1) | `01` |
| 8–23 | FC75(16) | all `00` |
| 24–26 | FC76(3) | `00 02 10` |
| 27 | 0C0A(1) | `00` |
| 28–29 | 0C26(2) | `60 00` |
| 30 | FC72(1) | `23` |
| 31–36 | FC79(6) | `07 80 00 06 03 07` |
| 37–43 | FC7A(7) | `03 40 1F 40 1F 00 04` |
| 44–45 | FC7D(2) | `80 00` |
| 46 | — unused | `00` (**byte 46 never consumed; record is 47 B, script consumes 46**) |

**LID79 defaults (V):** sec file_off `0x101304` (=VA `0xF03697D0`−`0xF02684CC`), 47 B →
`bt_lid79_default.bin`, sha256 `1bdf3a80…af8a8`, hexdump in work/`gen.py` output; **byte-identical
to in-tree `bt_lid79_default[47]`** (btif.c:218, programmatic compare this pass: match True).
Read path: alice init `0x102B2F50` allocs 0x38, reads LID 79 rec1 47 B → `buf+4` via ARM veneer
prim `0x10037C40` (slot bytes `04 F0 1F E5 D5 76 2F F0` → sec `0xF02F76D5`), then calls tick fn(0).

**Tick fn `0x103054D8` role (V, refined):** stack template `00 66 00…` (8 B @`0x10305570`);
seeds PRNG (prim `0x10036664`: 55-step LCG fill, table `0xF0165238`, consts `0x10DCD`/`0x66D619E1`,
seed from `0x100414F8` chain), steps it (`0x10036690`, lagged-Fibonacci mod `0x36`, returns u16-masked
sum), divides by `~0` via ARM `__aeabi_uidivmod` prim `0x100336EC` (remainder = PRNG word in r1);
stores `[ctx+0x44]=word`, `[ctx+0x40]=1`; patches template[0..1]=`[0xF0058388]` platID,
template[2..5]=word; mirrors into record `Q[4..5]=platID`, `Q[6..9]=word`; write-back via alice
wrapper `0x1032EFC8` → prim ARM veneer `0x10037C30` → sec `0xF02C58C7` (copies head6 to
`0xF00AD4B8` + record, then NVRAM write lid79/47 B). Script builder additionally overwrites
FC1A payload[2..5] from `[ctx+0x44]` when `[ctx+0x40]` set, and has platID-specific skips
(0x6612-family tick call at idx0; 0x6255/6 skip FC1A). Custom `bt_lid79_build_params` (tick-arg
or `~0`) is an approximation of this PRNG word — flag for HW (S).

### A4. Patch framing re-verified from dump.bin (V)

Blob @flash_off `0x7C9E6` (XIP `0x1007C9E6`), len `0x7228`=29224, sha256
`54d581d2e52b7862…dac51160f` (matches AUDIT); identical bytes in prim.bin (file_off `0x72436`).
First bytes `FF FF FF FF E4 00 00 00 30 B0 02 00…`; nonzero tail ends at blob idx 27288
(`0x6A98`), final 1935 B are zero padding (still sent). Chunk math recomputed: 29224 = 121×240+184
→ **122 chunks**: idx0 type0, idx1..120 type1, idx121 type2; plen = n+5 (245=`0xF5` full, 189=`0xBD`
last); wire frame `01 C4 FC | plen | type | n-lo n-hi 00 | data[n…]` (9 B overhead/chunk, 30322 B
total). Stock FCC4 builder `0x102BEC28` confirmed this pass: `[ctx+2]` type latch, `[ctx+0x10]`
offset, `[ctx+0x54]` total, `[ctx+0x3C]` source; first-chunk zeroing requires type==0 **and**
`[ctx+0]==1` (zeroes packet data[0..3] — custom code omits the `[ctx+0]` condition, S-risk).
Checker `0x102BEF7C`: CC with opcode FCC4 → `0x13` repeat (next chunk); offset≥total → reset
offset/type, advance; platID `0x6626` sets `[ctx+7]`. Source select (`0x102BED06`, 0 direct
callers found — U): SD file variant skips 30-B header (`src=[ctx+0x24]+0x1E`, len=size−30) vs
flash blob used whole (`0x1007C9E6`, `0x7228`); one alternate arm sets src=blob−30/len+30 (U).
Custom `bt_patch_download` matches framing; stock waits per chunk (checker/walker), custom
in-tree now waits per chunk via `hci_recv_event` (AUDIT G3 partially closed in-tree).

---

## TASK B — Audio

### B1. AFE clock-mode table — all 23 entries (V)

Sec file_off `0x1035F4` (=VA `0xF036BAC0`−`0xF02684CC`), 92 B, sha256 `ba09f468…c7f` →
`afe_clock_table.csv` (with per-mode register effects of prim `0x10033D88`). Modes 0–11:
`0:{022D,0002} 1:{0001,022E} 2:{0000,022F} 3:{022D,0000} 4:{0001,022C} 5:{0,0} 6:{0,0}
7:{0002,0} 8:{0,0002} 9:{0200,0} 10:{0400,0} 11:{0800,0}`; 12:`{1000,0}`; 13:`{FFFF,FFFF}`
(sentinel-like); 14:`{0,0}`; 15–22: rising pairs `0015/0034, 0082/0148, 0337/0814, 1449/32F5,
43CB/47CF, 4C10/5092, 5558/5A67, 5FC2/656F` (data-like; likely adjacent table swept into the
92-B copy block — S). Observed caller modes via sec veneer `0xF02EAFA0`→prim `0x10033D89`
(ARM stub `04 F0 1F E5 89 3D 03 10`, **10 BLX callers**): modes 0,1,3,4,6,7,8 seen
(mov-immediates at sites `0xF02700xx,0xF02AF24C/260,0xF02D1836/40,0xF02DB78C,0xF03009BA`).

Copy init prim `0x10033DF0` (**V, 23 dwords**): src block base = `0xF036BAC0−0xB8` +
`u16[0xF008C31C+8]*92`, dst `0xF008C454`, loop `cmp #0x17` (23× `stm`). Refinement vs
AUDIO_RESEARCH §3.3: dst is prim-RAM `0xF008C454`, while `0x10033D88` reads sec-RAM
`0xF036BAC0` directly (provided by secmain file image) — two copies exist; block index word
at RAM `0xF008C31C+8` is not in any file image (U: statically 2 would select the table).

### B2. AFE apply + route-up stable state (V)

**Sec `0xF0302EBC(on=r0, sub=r1)`** (file_off `0x9A9F0`; lock via `0xF02EB630/638`):

- ON branch (on≠0): `[0xA001022C]|=0x13`; `[0xA07200A0]|=2`; `[0xA07200A8]=0x1406`;
  `[0xA07200A4]|=1`; `[0xA07200AC]|=3`; call `0xF0305DB8(1)`; `[0xA072009C]|= (sub?3:2)`;
  `[0xA0720080]|=0x60`; `[0xA07200BC]=0x11A1`; `[0xA07200B8]|=1`; **`[0x82C00028]=0x0100`**;
  `[0x82CD0214]|= 0xF or 0xC or 3` (by `0xF0306402`/`0xF02BFB08`/`0xF008E3B0+0x17`);
  **`[0x82CD0000+(sub?0x20:0)]|=1`; `[0x82CD0210]=1`**.
- OFF branch (on=0): `[0xA0720080]&=~0x60`; `[0xA072009C]&=~3`; `[0xA07200AC]&=~3`;
  `[0x82CD0210]&=~1`; `[0x82CD0000+(sub?0x20:0)]&=~1`; `[0x82CD0214]&=~0xF`;
  **`[0x82C00018]=0x0100`**; `[0xA07200B8]&=~1`; `[0xA07200BC]=0x1021`; `[0xA07200A4]&=~1`;
  `[0xA001022C]&=~0x10`.

**Route handler sec `0xF02A5068`** (pop `@0xF02A5200`; 1 BL caller `@0xF0305ABA`) direct
`0x82CD0000` writes: teardown `[+0x1C]&=~0x20` (after apply(0,0)) or `[+0x00]=0` (alt shortcut,
no apply); up `[+0x1C]&=~0x20` (after apply(0,1)) or `[+0x20]=0` (alt idle). **It never sets
bit5 and never calls apply with on≠0.** The actual speaker-up sequence is caller
`0xF0306FDC`: if `[0x82CD0020]` bit0=0: **`[0x82CD001C]|=0x20`**, then `apply(1,0)`,
`[ctx+0x19]=1`. Second ON caller `0xF02B6708`: gain `bits9:6 @0x82CD0024` from selector
`0x3E..0x42`, then `apply(1,1)`. So the stable **ON (speaker) snapshot** = bit5 of
`0x82CD001C` **set**, apply(1,0) writes above (incl. `[0x82C00028]=0x0100`, `[0x82CD0000]|=1`,
`[0x82CD0210]=1`); stable **OFF** = bit5 cleared, apply(0,0) writes (incl. `[0x82C00018]=0x0100`,
bit0 cleared). Prior wording "route-up" for the `0xF02A5068` handler is misleading — it is a
teardown/rearm handler; correct the record (V). Clock-word writers (9 LDR sites, 5 pool
clusters: `0xF0272B70,0xF0273210,0xF027F914,0xF02FFE00,0xF030300C`): pattern verified at
`0xF0272ACE`/`0xF02731A0` — `strh 0x200,[0x82C00020]`, route-helper calls, then
`strh <computed>,[0x82C00010]` (2ACE) or `0x200` again (3210 cluster).

### B3. PcmSink ctx vs DZ09 dpram.h (V for ctx; S/U for DZ09 correspondence)

Ctx is ARM RAM reachable as pool `0xF00AC96C−0x20=0xF00AC94C`. Verified fields (sink fns +
caller fn `0xF02C99xx` + per-frame node fn `0xF02CD526` which shares +0/+0xA layout):
`+0x00` u16 off-words, `+0x0A` u16 bank, `+0x0C` u16 count, `+0x14` u16 sample accumulator
(caller), `+0x18` u8 busy, `+0x19` u8 completion-pending (sink clears after cb `0xF030310C(0,4)`),
`+0x1A` u8 cb-done latch. **Correction:** the sink gate byte is at `0xF00AC976 = ctx+0x2A`
(pool+0xA), not ctx+0xA (AUDIO_RESEARCH §5.1 conflated pool-relative and ctx-relative offsets);
gate≠0 suppresses copy/silence but still fires the completion callback.

DZ09 (`DPRAM_CPU_BASE=0x82200000`, `DPRAM_BASE(v)=base+2v`): **agreement** — word addressing
and the `0x82200000` CPU base match the sink dest formula `0x82200000+(bank<<16)+(off<<1)`
units exactly. **Disagreement by layer** — DZ09 speech-ctrl block @byte `0x7AD8`
(`DP2_SP_CODEC_CTRL_BASE`: COD_CTRL/DEL_R/DEL_W/DEL_M/MODE/VAD/MUTE…) is a DSP-side codec
delay-line struct with no bank/count/state fields; it has no counterpart to the ARM ctx, and
the ctx has no DZ09 counterpart. Sink mailbox addrs `0x82207C40` (status nibbles @+0x18/1A)
and `0x82207DC0` (+0x0A) fall in DZ09 unnamed gaps (VM-ctrl tail / past `0x7CEE` named fields)
— DZ09 cannot name them for this firmware (U; DZ09 is a different/older tree, reference only).

### B4. The two prim `0x82200000` refs @`0x10028ADB` / `0x1003410C` (V)

- **`0x10028ADB` is a false positive** (unaligned dword overlap): bytes `00 00 20 82` span
  `movs r4,r0; movs r0,#0; sub sp,#8` inside fn `0x10028AD8` (ctx getter via SRAM veneers
  `0x1000B070/058`, `0x1003A564/584`; inventory callers `0x10037628`,`0x10038B46`). LDR census:
  no instruction references a pool there (pools are 4-aligned). No DPRAM purpose.
- **`0x1003410C` is a real aligned pool slot** in block `@0x10034108 {0x82100000,0x82200000,
  0x83030000,0xF008BD2C}` (file_off `0x29B58`), used by native-order copy helpers
  `0x10033F22` (→821, LDR `@0x10033F28`) and `0x10033F4A` (→822, LDR `@0x10033F50`) —
  plain u16 copies `dest=base+(bank<<16)+(off<<1)`, no byte-swap (twins of BE helpers
  `0x10044F0C`/`0x10044EC4`) — and loader-init `0x10033F72` (`0x83030000` doorbell sequence
  `0xC,0xD,0xE,0xF`). Neither native helper has any BL/pool caller found (S/U: dead helpers
  or computed-pointer dispatch). Bank table `@0x100BAF14` = `{base,len}` pairs
  (`82200000/800, 82200000/8000, 82210000/8000…`) for the island loader.

### B5. Sec paired pools `0xF035D7B0/B4` (V: second writer, not a second PcmSink)

Adjacent literal slots belong to **stream-commit fn `0xF035D640`** (push `@0xF035D640`,
file_off `0xF5140`): dest = `[sp+0x18]+(idx<<1)+(mode==6||mode==0x1C ? 0x82200000 :
0x82100000)` where mode=`[sp+0x10]` (from `0xF0302EB0`), idx=`r4`. Two paths: single-u16
write (word built as `byte<<8|u16 @0xF035D6E6`) and byte-swap copy loop
(`ldrb+1<<8|ldrb`, or memset via `0xF0358950`). Different ctx (stack args), different dest
formula (base-pointer + mode-selected bank) from PcmSink — a distinct voice/stream DPRAM
writer sharing the bank bases. This region (`0xF0356xxx–Dxxx`) also holds the sole
`afeCopy` veneer caller `@0xF0356EDE`.

---

## Corrections to prior docs

1. AUDIO_RESEARCH §5.1 gate offset: ctx+0x2A, not +0x0A (pool-relative). §5.3 "route-up" is
   teardown/rearm; true speaker-up is `0xF0306FDC` caller (bit5 **set** + apply(1,0)).
2. AUDIO_RESEARCH §3.3 copy-fn dst `0xF008C454` ≠ afe-fn table `0xF036BAC0` (two copies).
   §3.4 "5 sites" = 5 pool clusters / 9 LDR sites. §7 prim `0x10028ADB` ref = false positive.
3. AUDIT §5: write-back veneer chain is alice wrapper `0x1032EFC8`→prim `0x10037C30`→sec
   `0xF02C58C7` (not a direct prim call); tick word is PRNG-derived (seed/step/uidivmod),
   not a raw tick read. RESEARCH §9 "tick word (`~0` if 0)" describes custom approximation.
4. STOCK_RE §11.0 `FC7C` typo reconfirmed (`FC7D` in table+builder+code).
5. RESEARCH §9 dead-code bullet: stock path was never dead — indirect via walker (A1).

## Open (U)

- Caller of FCC4 source-select fn `0x102BED06` (no BL/pool hit; likely table/computed).
- AFE copy block index `u16[0xF008C31C+8]` runtime value; entries 15–22 semantics.
- Native copy helpers `0x10033F22/4A` dispatch (dead vs computed ptr).
- Sink gate byte `ctx+0x2A` writer(s); mailbox fields `0x82207C40/DC0` DZ09 names.
- HW: per-chunk ACK existence (HW_TEST F2/F4), CTRL/DMA gating — unchanged, see HW_TEST.md.

## Reproduction

```sh
python3 work/gen.py    # afe_clock_table.csv, bt_lid79_default.bin, bt_hci_script.{bin,csv} + patch verify
python3 work/sites.py  # btaudio_sites.csv
# scans: work/scan.py (BL/BLX-imm + LDR census; see work/*.txt for per-fn disasms)
```
