# Stock MSDC0 command/DMA path transcription — for DMA promotion

**Date:** 2026-12-13 · **Scope:** Lava A3 (MT6261) stock `primary.bin` MSDC0
CMD17/DMA path, transcribed to promote DMA in custom firmware (currently
PIO-only; DMA experiment chan-2 timed out at CMD accept).
**Inputs:** `primary.bin` (VA = file_off + `0x1000A5B0`), prior
`docs/reports/SD_RESEARCH.md`, prior disasm `/tmp/opencode/re_work/sd_re/`,
current `firmware/hal/sd.c` (read-only comparison), datasheet
`/tmp/opencode/sweep/MT6261D_datasheet_v04.txt` §3.16 (MSDC0 `0xA0130000`) and
§3.17 (MSDC1 `0xA0270000`).
**Reproducer:** `disasm_sddma.py` in this directory (python3 + capstone 5.0.7);
raw outputs `all_disasm.txt`, `full_sweep.txt` (auxiliary), plus per-function
extracts listed in §7.
Confidence: **V** = verified in disassembly this pass, **S** = strong evidence /
inference from verified code, **U** = still open (value not present in
`primary.bin` code — see §6).

---

## 0. Corrections to prior work (load-bearing)

These change how an implementer must read SD_RESEARCH §3/§4. All V.

| # | Prior claim | Correct transcription |
|---|---|---|
| C1 | "caller `0x1000EC24`" as if a function entry | `0x1000EC24` is the **BL instruction itself** inside the read function whose entry is **`0x1000EC0C`** (`push {r1-r7,lr}` at `0x1000EC0C`). DMAEN set site `0x1000EC0E` in the task brief is the `ldr r6,[pc]` (MSDC base); the actual set is `0x1000EC1C-1E` (`orrs r1,1<<17; str [r6]`). |
| C2 | §3: ctx `+0x24` = "CMD word", builder arg0 = cmd_index/arg | Builder arg0 = **buffer pointer**. Normal path: `str arg0,[ctx+0x24]` (`0x10011D52`). Card-type-1 path: `str 0xED04,[ctx+0x24]`, `str arg0,[ctx+0x48]` (`0x10011D4A-4E`). Callers prove it: read caller passes its r1 (buffer) as arg0 and its r0 (card addr) only later as SDC_ARG (`0x1000EC12`, `0x1000EC3E`). |
| C3 | §3: ctx `+0x1C` = "resp template" `0x10011EC9` | `+0x1C` = **completion callback pointer** (or 0). `0x10011EC9` is a Thumb pointer to the unlock function at `0x10011EC8` (lock-release `0x100428D0(ctx+0x40,0x100,0)`). Set when transfer exceeds the small-transfer threshold (`0x10011D80-82`); forced to 0 for small transfers (`0x10011D7C`) or when helper `0x10037CA8`/`0x1024DE5C` returns 1 (`0x10011D94-9A`). GDMA helper stores it per-channel and sets CON bit15 when nonzero (`0x10039F84-9A`). |
| C4 | §3: arg1 = "blklen-ish", `+0x14 = min(arg1<<2, 0x7F<<9)` | arg1 = **transfer length in words** (callers pass `count<<7`; CMD6 caller passes `0x10`). `+0x14` = `min(len_after_optional_<<2, 0xFE00)` normally, `min(...,0x400)` if cardtype==1 (`0x10011DF6-E06`). The `<<2` happens only on the unaligned path (`0x10011DB2`). For aligned CMD17 single: `+0x08=+0x14=128` (words). |
| C5 | §3: builder CON bit2 RMW is the channel programming | Builder RMW (`0x10011DCA-EA`) is **preliminary**; the GDMA helper then programs CON wholesale (`str r6,[chan+0x14]` at `0x10039F9C`), and `0x10011F44` **post-clears bit2** in one flag combination (`0x10011F90-FAC`). Final CON for CMD17 aligned read = `0x16`, or `0x12` if `ctx+0x68==1 && ctx+0x2B==1` (S, see §3). |
| C6 | §4 / task: "FIFO-clear-before-arm" in stock read path | Stock read caller **never** calls the FIFO/RST helper `0x10037408` before arming. That helper is an **RST pulse** (MSDC_CFG bit1), not FIFOCLR (datasheet MSDC_CFG bit1=RST, bit2=NOCRC; there is no FIFOCLR bit in MSDC_CFG). It is called only *after* transfers (`0x1000EC7A/ECE0/ECE4`, error paths) and once at init (`0x1000EA3A`). Before arming, stock clears only the **GDMA channel** twice (builder entry + helper entry, via `0x1003D330`). |
| C7 | §3 templates: "resp-type bits [9:8]" (in `sd.c` comment, propagated) | Datasheet SDC_CMD: RSPTYP is bits **[9:7]** (3 bits), IDRT bit10, DTYPE bits[12:11], RW bit13, STOP bit14. `sd.c` code (`resp_type<<7`) is right; its comment is wrong. Templates in §4 use the datasheet fields. |
| C8 | (new) CMD24 template resp type | Stock CMD24 word `0x2B98` encodes RSPTYP=111 (**R1b**), while CMD25 `0x3099` encodes R1. Transcribe verbatim for writes; do not "correct" to R1. |

SD_RESEARCH §2 (init `0x1001063C`) re-verified field-by-field and **correct as
written** (V): CLKACB_CFG bit7 clear (`0x10010642-46`), DTO field-set
`0x50<<24` on SDC_CFG (`0x10010648-52`, helper `0x10037248` = masked
field setter, verified), CLK_CONDD (`0xA0010100+0xC`) bit0 set
(`0x10010656-5E`), MSDC_CFG bits[4:3] clear (`0x10010660-6A`), `ctx[0]=0x17FFC`
(`0x1001066E-72`), divider `0xF0` (`0x10010674-76`).

---

## 1. Caller ctx defaults — read caller `0x1000EC0C` (contains BL `0x1000EC24`)

Extract: `disasm_1000EC0C_read_caller.txt`. Single-block entry point is the
vtable wrapper at `0x10010A64` (`r2=1; bl 0x1000EC0C`), listed in the driver
descriptor table at `0x100BD83C-0x100BD850` (V, §6.3).

Entry convention (V): `r0 = card address` (later SDC_ARG), `r1 = buffer ptr`,
`r2 = block count`.

Register-level pseudocode (CMD17 single-block instance in the right column):

```c
// stock_read_multi(r0=card_addr, r1=buf, r2=count)  @0x1000EC0C
r7 = r0;                       // card addr, saved for SDC_ARG   @EC10
r0 = r1;                       // builder arg0 = buf             @EC12
r5 = r2;                       // count                          @EC16
MSDC_CFG |= (1<<17);           // DMAEN, BEFORE builder/GDMA/CMD @EC14-1E  (V)
builder(buf, count<<7, 0);     // BL @EC24 (r1=count<<7 @EC20, r2=0 @EC22) (V)
ctx->sub[0x15] = (u8)SDC_DATSTA;   // read clears DATSTA; r0=0xA0130044 @EC28-34 (V)
tmpl = (count==1) ? 0x891 : 0x1092;             // pools @EC36/EC3C (V)
rc = sdc_cmd_send(tmpl, card_addr);             // BL 0x10037FBC @EC40 (V)
if (rc) goto err;
rc = sdc_csta_check();                          // BL 0x10037F84 @EC48 (V)
if (rc) goto err;
rc = gdma_wait_chunks();                        // BL 0x10011BA4 @EC50 (V)
if (rc) { /* log DATSTA to ctx+0x35, error exit */ goto err; }  // @EC58-70
rc = datsta_classify();                         // BL 0x10010DE0 @EC72 (V)
if (rc) goto err;
fifo_rst_pulse();                               // BL 0x10037408 @EC7A (V)
MSDC_CFG &= ~(1<<17);                           // DMAEN clear @EC86-88 (V)
if (count==1) {
    // wait SDC_STA bit4 (FEDATBUSY) clear, counter 0x40000    @EC8E-9C (V)
    // CMD13-ready poll via 0x100373A4, max 0x100 iters,
    //   exit when (RESP0<<19)>>28 == 4                         @ECA2-C4 (V)
} else {
    // multi: busy-spin on otherctx+0xC bit31, then BL 0x10010B44 (CMD12 stop) @ECC6-D8 (V)
}
fifo_rst_pulse(); fifo_rst_pulse(); return 0;   // @ECE0-E8 (V)
err: DMAEN clear @ECF2; RST pulse @ECF6; (count>1: CMD12 @ECFE-00);
     CMD13 poll once @ED0E; store DATSTA->[sp+4] @ED16-18; RST pulse; return rc;
```

**Exact pre-builder ctx state:** the read caller sets **no ctx fields itself**
before the BL (V — the only writes between entry and BL are the register moves
above and the DMAEN RMW). All per-command ctx defaults come from (a) builder
arguments `(buf, count<<7, 0)`, (b) builder-internal computation (§2), and
(c) pre-existing ctx fields that builder only reads: chan byte `+0x3C`,
subdesc ptr `+0x18`, flags `+0x68`, `+0x2B`, `+0x46`, mutex `+0x40` — none of
which is written anywhere in `primary.bin` code (searched binary-wide for
strb/str/movs-offset stores; U, §6). `ctx+0x34/+0x35` (CMDSTA/DATSTA captures)
are written by the send wrapper on every command (`0x10038060-6E`), and
`ctx+0x35` again by the caller at `0x1000EC2C-34`.

Write sibling (V): entry `0x1000ED70` (wrapper `0x1000EEA8` forces count=1),
guards on otherctx byte `+0x60+0x1D!=0` → return `0x10` (`0x1000ED7E-86`),
DMAEN set `0x1000ED8A-92`, builder `(buf, count<<7, 1)` at `0x1000ED98`,
templates `0x2B98`/`0x3099`. Third builder caller (CMD6, `0x10013A14`):
field-set BLKLEN=`0x40`, DMAEN set `0x10013A28-30`, builder `(buf=0xFD04,
0x10 words, 0)`, template `0x886`, DMAEN clear on exit — same shape (V).

## 2. Builder `0x10011D20` full pseudocode

Extract: `disasm_10011D20_builder.txt`. Args (V, from all three callers):
`r0=buf_ptr`, `r1=len_words`, `r2=flags` (0=read, 1=write).
`ctx = *(void**)(0xF0057CA4+4)`; `sub = ctx+0x20`.

```c
void builder(u32 buf, u32 len_words, u32 flags) {          // @0x10011D20
  gdma_chan_reset(ctx->chan_byte);          // BL 0x1003D330 @D30: [chan+0x18]=0,[chan+0x20]=0x8000 (V)
  lock(ctx->word40, 0, 2);                  // BL 0x100428D0 @D3C (V)
  if (ctx->cardtype46 == 1) {
      ctx->buf48 = buf; ctx->word24 = 0xED04;              // @D4A-4E (V)
  } else ctx->word24 = buf;                                // @D52 (V)
  if (flags != 0) {                          // write path
      ctx->timeout0C = (len_words>>5) + 0x32;              // @D5C-60 (V)
      ctx->byte10 = 0;                                     // @D66 (V)
      thresh = 0x100;                                      // @D62-64 (V)
  } else {                                   // read path
      ctx->timeout0C = (len_words>>7) + 0x32;              // @D6C-6E (V)
      ctx->byte10 = 1;                                     // @D72 (V)
      thresh = 1<<10;                                      // @D74 (V)
  }
  if (len_words <= thresh) { single=1; ctx->cb1C = 0; }    // @D76-7E (V)
  else                     { single=0; ctx->cb1C = 0x10011EC9; } // @D80-82 (V)
  if (helper_37CA8()==1 || helper_1024DE5C()==1) { single=1; ctx->cb1C=0; } // @D84-9A (V; helpers U)
  aligned = ((buf & 3)==0) || (ctx->cardtype46==1);        // @D9C-DAC (V: (buf<<30)==0 test)
  len = len_words;
  if (!aligned) { r3=0; len = len_words<<2; }              // @DB0-B2 (V)
  else r3 = 1;                                             // @DAC (V)
  ctx->word08 = len;                                       // @DC0 (V)
  sub[0x18] = single;                                      // ctx+0x38 @DC2 (V)
  sub[0x19] = r3;                                          // ctx+0x39 @DC4 (V)
  // CON bit2 pre-RMW on GDMA chan (overwritten later by helper; see §3):
  if (ctx->byte68==1 && ctx->byte2B==1) GDMA_CON[chan] &= ~4;  // @DCA-DDC (V)
  else                                 GDMA_CON[chan] |=  4;   // @DE0-E8 (V)
  cap = (cardtype46==1) ? (1<<10) : (0x7F<<9);             // @DF6-00 (V)
  ctx->blk14 = (len <= cap) ? len : cap;                   // @E02-06 (V)
  // FIFO threshold + IOCON[9:8] (§2.1 below)               // @E08-E96 (V)
  if (cardtype46==1 && ctx->byte10==0) { memcpy(0xED04, ctx->buf48, ctx->blk14<<2);
                                         ctx->buf48 += ctx->blk14<<2; } // @E5A-76 (V)
  if (r3 != 0) { ctx->byte11 = 2; sub[8] = 0; }            // @E78-80 (V)
  else         { sub[0] = 1; ctx->byte11 = 0; sub[8] = 1; } // @E9A-A6 (V)
  gdma_arm_postamble();                   // BL 0x10011F44 @EA8 (V)
}
```

Concrete CMD17 single-block values (aligned buf, cardtype 0): `timeout=51`,
`byte10=1`, `cb1C=0`, `single=1`, `aligned=1`, `word08=blk14=128`,
`byte11=2`, `sub[8]=0`. Full field table incl. pre-existing fields:
`msdc_ctx_defaults.csv`.

### 2.1 FIFOTHD / IOCON[9:8] selection inside builder (V)

`field_set(0xA0130014 /*MSDC_IOCON*/, val, mask=0x300)` at `0x10011E4C`/`0x10011E96`,
plus MSDC_CFG bits[27:24] RMW:

- unaligned (`r3==0`, `0x10011E84`): FIFOTHD=1 (`|=1<<24`), IOCON[9:8]=0, `sub[0]=1` (set at `0x10011EA2`).
- aligned && `*(u8*)0xF009A450==1` (`0x10011E1A-38`): FIFOTHD=4 (`|=1<<26`), IOCON[9:8]=1, `sub[0]=1`.
- aligned && global!=1 (`0x10011E3A-4A`): FIFOTHD=1, IOCON[9:8]=0, `sub[0]=0`.

Global byte `0xF009A450` value: U (RAM cell, no writer found in primary.bin).
Datasheet FIFOTHD: "must be set according to DMA burst; single mode → 1"
(§3.16, OCR `060001`). Default branch matches our `sd.c` init (`FIFOTHD=1`,
IOCON low bits 0).

### 2.2 GDMA-arm postamble `0x10011F44` (called by builder, V)

```c
// args to helper: chan=ctx+0x3C, desc=ctx+0x10, arg2=0, arg3=ctx+0x28,
// stack args (0, 1)  @F48-5E
gdma_helper(chan, desc, 0, sub[8], 0, 1);                    // BL 0x10039DA4 @F5E (V)
if (ctx->cardtype46==1) goto F90;                            // @F68-6A (V)
if (ctx->byte68 != 0) goto F90;                              // @F6E-72 (V)
if (ctx->byte11==2 || ctx->byte11==0)
    ctx->word24 += ctx->blk14<<2;                            // advance chunk buf @F74-8C (V)
return;
F90: if (ctx->byte68!=1) return;                             // @F94-96 (V)
     if (ctx->byte2B!=1) return;                             // @F9C-9E (V)
     GDMA_CON[chan] &= ~4;                                   // @FA0-FAC (V)
```

Note the buffer advance happens **after** the helper has programmed the
channel — so the current chunk uses the pre-advance `word24`, and the wait
loop's next iteration (`0x10011CF4`, `0x10011BA4` loop) re-arms with the
advanced pointer. For CMD17 single the advance is harmless (transfer done).

Helper descriptor layout as used by MSDC (V from `0x10039DA4` trace, §3):
`desc=ctx+0x10`: byte0=type (1 read/0 write), byte1=`0x11`, word+4=`blk14`
(count), word+8=`ctx+0x18` sub-struct ptr (U value), word+0xC=`cb1C`
(callback). The `r4=0x10` oddity at `0x10039EAC` and channel-base
reconstruction via veneer `0x10037CB8` (`r5 = ret<<16` at `0x10039EAA`)
could not be fully resolved (U) — but the helper's direct stores are
unambiguous: `[chan+0x2C]=subdesc[4]`, `[chan+0x10]=desc[4]`,
`[chan+0x14]=CON`, `[chan+0x18]=0x8000` when stack-arg6!=0 (`0x10039F9C-A05C`).

## 3. GDMA arming sequence as used by MSDC (copyable list)

This is the MSDC-specific sequence (builder + caller + postamble), **not**
the generic helper in isolation. VAs are stock.

1. **DMAEN on** — read `0x1000EC14-1E`: `MSDC_CFG |= 1<<17` (before builder,
   before GDMA programming, before CMD). Write `0x1000ED8A-92`; CMD6
   `0x10013A28-30`. Datasheet: DMAEN "must be set up before command register
   is written" (§3.16).
2. **GDMA channel reset** — builder entry `0x10011D30` → `0x1003D330(chan)`:
   `[GDMA+chan<<8+0x18]=0`, `[GDMA+chan<<8+0x20]=0x8000` (ack). (V)
3. **Lock** — `0x100428D0(ctx+0x40,0,2)` (`0x10011D34-3C`). Skip in
   single-threaded FW (S).
4. **Ctx fill** — §2. Includes CON bit2 pre-RMW (§2, overwritten at step 7).
5. **FIFOTHD=1, IOCON[9:8]=0** (default branch) — `0x10011E84-96`. (V)
6. **GDMA helper entry** (`0x10039DA4` from `0x10011F44`): idle poll on
   `[0xA0070000]` bit `1<<((chan-1)*2)` (`0x10039DB4-DC4`, V), channel reset
   again via `0x1003D330` (`0x10039DC6`, V), validation calls (noop for MSDC
   descriptor values, V/S), then program (aligned-read path,
   `arg2=0,arg3=0`):
   - `[chan+0x2C] = subdesc[+4]` (dest buffer) — `0x10039EBA-EE4` path (V)
   - `[chan+0x10] = ctx->blk14` (=128 words) — `0x10039F9E-A0` (V)
   - `[chan+0x14] = CON` — `0x10039F9C` (V, value below)
   - `[chan+0x18] = 0x8000` (start; stack-arg6=1 from F44) — `0x10039F9E-A05C` (V)
7. **Post-clear**: if `ctx+0x68==1 && ctx+0x2B==1`, `CON &= ~4` (`0x10011FA8-AC`). (V)
8. **Issue CMD** via `0x10037FBC(template, card_addr)`: `SDC_ARG=arg`;
   `SDC_CMD = template | *(u32*)0xF00C1F70` (`0x10038088-90`, OR-word U,
   presumed 0); response wait `0x10012718` polls CMDSTA. (V/U)
9. **CSTA check** `0x10037F84`: returns 0 iff RESP0[31:16]==0 (V).
10. **GDMA-done wait + chunk loop** `0x10011BA4`: recomputes timeout
    (`cap 0x96`, `<<3` if both flags 1), polls `[GDMA]` status bit
    `1<<((chan-1)*2)` (`0x10011C26-38`, V), second poll at `0x10011C7C-8E`
    (error `0xC7` on timeout), subtracts chunk, re-arms via F44 for next
    chunk. Extract: `disasm_10011BA4_gdma_wait.txt`.
11. **DATSTA classify** `0x10010DE0` (delay 0x96, poll DATSTA low16, store
    byte to `ctx+0x35`, classify bits → 0/7/10/0xC7). (V)
12. **RST pulse** `0x10037408`, **DMAEN clear** (`0x1000EC82-88` read;
    `0x1000EDE4-EA` write), SDC_STA bit4 wait, CMD13-ready poll. (V)

**No MSDC FIFO clear before arming** (C6). The only pre-arm clears are the
two GDMA channel resets (steps 2, 6).

### CON value for CMD17 aligned read (V trace, one U input)

Helper base: `arg3==0 → r6=0x14` (`0x10039EB4`, `0x10039EC0-C8`).
`desc[1]=ctx+0x11=2` branch (`0x10039F66-82`): `r6 |= 2` → **0x16**.
Optional `+0x200` if `subdesc[0]==1 && (subdesc[1]>>2)!=0` (`0x10039F70-7E`):
subdesc[0]=`ctx+0x20` (0/1 per §2.1 global), subdesc[1]=`ctx+0x21` (U byte).
Step 7 may then clear bit2 → **0x12**.

So recommended CON candidates in priority order: `0x16`, `0x216`, `0x12`, `0x14`.
Unaligned read: base `0x34` (arg3=1), byte11=0 branch (`0x10039FC0-D6`):
CON = `0x34` (+0x200 optional). Our buffers are aligned; ignore for promotion.

**Channel allocation policy:** ctx-allocated byte `+0x3C`, read at builder
entry (`0x10011D2C`), never written in primary.bin code (U). No allocation
loop exists in the MSDC path; the value must be baked into the RAM load
image of the ctx struct. The driver descriptor at `0x100BD834`
(`{ram=0xF00C1F80, size=0x12C, read1, readN, write1, writeN, init, ...}`)
is the likely registration record whose RAM image is copied at boot (S).
Chan numbering is 1-based in helper/wait math (`(chan-1)*2` bit,
`chan<<8` base) (V). Value guess: **1** (S — first channel, MSDC0;
USB uses 4–7, BTIF 15/16 per stock callers/Datasheet §3.14).

## 4. Command templates

Full table: `cmd_templates.csv`. All templates are SDC_CMD words passed in
r0 to `0x10037FBC` (r1 = SDC_ARG); BLKLEN is **never** in SDC_CMD — it lives
in SDC_CFG (`0xA0130020`) bits[11:0], set persistently by the CMD16 helper
(`0x100126C8`: template `0x90` + `field_set(SDC_CFG, blklen, 0xFFF)` at
`0x10012704`) or per-command (`0x13A20` CMD6: `0x40`). Datasheet confirms:
SDC_CMD `[5:0]` CMD, `[9:7]` RSPTYP, bit10 IDRT, `[12:11]` DTYPE,
bit13 RW, bit14 STOP; SDC_CFG `[11:0]` BLKLEN (max 2048).

Requested set (V):

| CMD | template | resp | IDRT | DTYPE | RW/STOP | site |
|---|---|---|---|---|---|---|
| 0 GO_IDLE | `0x0000` | none | 0 | 0 | – | `0x100126B2` |
| 8 SEND_IF_COND | `0x0088` | R1 | 0 | 0 | – | `0x100124E2`, arg `0x1AA` |
| 17 READ_SINGLE | `0x0891` | R1 | 0 | 01 | – | `0x1000EC36` |
| 18 READ_MULTI | `0x1092` | R1 | 0 | 10 | – | `0x1000EC3C` |
| 24 WRITE_SINGLE | `0x2B98` | **R1b** | 0 | 01 | RW | `0x1000ED9C` |
| 25 WRITE_MULTI | `0x3099` | R1 | 0 | 10 | RW | `0x1000EDA2` |
| 41 ACMD41 | `0x01A9` | R3 | **0** | 0 | – | `0x10012060/6E` (after CMD55 `0xB7`) |
| 55 APP_CMD | `0x00B7` | R1 | 0 | 0 | – | `0x10012496` |

Plus (V): CMD2 `0x0502` (R2+IDRT), CMD3 `0x0303` (R6), CMD7 `0x0387` (R1b),
CMD9 `0x0109` (R2), CMD12 `0x438C` (R1b+STOP, special-cased in send wrapper),
CMD13 `0x008D`, CMD16 `0x0090`, CMD6 `0x0886`, ACMD51 `0x08B3`.
Our `firmware/hal/sd.c` sdc_cmd construction already reproduces CMD0/2/3/7/8/
16/17/41/55 templates exactly (resp_type<<7, DTYPE bit11 for blk>0) — the
only stock divergence is CMD24-by-copy (R1b) and ACMD41 IDRT, neither of
which affects the PIO read path. Stock ACMD41 OCR arg: `0x40FF8000` (v2 card,
CMD8 echo at otherctx+0x80==2) or `0x00FF8000` (`0x1001201A/22`); ours uses
`0x40300000/0x00300000` — works HW-verified, leave alone.

## 5. Verdict — recommended (chan, CON) + init delta + HW test

### 5.1 Recommended DMA read sequence (delta vs current `sd.c`)

Current `sd_read_sector_dma_ex` (chan-2 default, CON `0x16`) differs from
stock in four load-bearing ways. Fix all four, keep everything else:

1. **DMAEN before GDMA programming** (stock step 1). Move
   `MSDC_CFG |= 1<<17` to *before* the GDMA reset/program/start block.
   Currently set after `gd[0x18]=0x8000`. (V — prime suspect for the
   CMD-accept timeout together with #4; S that it alone fixes it.)
2. **Remove pre-arm `msdc_clear_fifo()`** in the DMA path. Stock does not
   clear FIFO/RST before arming (§3, C6). Side note: `msdc_clear_fifo`
   toggles MSDC_CFG **bit2 (NOCRC)**, while stock's `0x10037408` toggles
   **bit1 (RST)** — datasheet-verified. Do not retouch the proven PIO path
   for this; in the DMA path simply drop the pre-arm call (optionally do a
   stock-style RST pulse *after* DATSTA classify, step 12).
3. **Channel = 1 (try first), CON = 0x16.** Stock CON for aligned CMD17 is
   `0x16` (V trace §3); chan byte value is U but 1-based numbering + MSDC0
   mapping makes 1 the first candidate (S). Fallbacks in order:
   `(1,0x216)`, `(2,0x16)` retry-with-fixed-order, `(1,0x12)`, `(1,0x14)`.
4. **DMAEN clear after DATSTA classify**, not before (stock step 12 vs
   current early clear). Also keep FIFOTHD=1 + BLKLEN=512 explicit writes
   (already correct/safer than stock's persistent BLKLEN).

Everything else in the current DMA function already matches stock:
GDMA reset pair `[+0x18]=0,[+0x20]=0x8000`, dest `[+0x2C]`, count `[+0x10]=128`,
CON `[+0x14]`, start `[+0x18]=0x8000`, status-bit poll `1<<((chan-1)*2)` at
GDMA base, DATSTA error checks.

### 5.2 Exact HW test (existing console, no new code beyond the §5.1 delta)

After rebuilding with the delta, run in order on a mounted card:

```text
sdinfo                 -> confirm present/mounted (PIO baseline sane)
sdsec 0                -> PIO reference FNV (also prints sector 0)
sddma 0 1 0x16         -> EXPECT match=1 (promotion gate, SD_RESEARCH §8.3)
sdsec 0                -> still PIO-clean after DMA (DMAEN cleared, no latch-up)
sddma 1 1 0x216        -> only if 0x16 fails (subdesc bit9/direction hypothesis)
sddma 0 2 0x16         -> only if chan1 fails (chan byte = 2 hypothesis)
sddma 0 1 0x12         -> only if both fail (ctx+0x68==1&&+0x2B==1 post-clear case)
sddma 0 1 0x14         -> last CON variant (no bit1)
```

`match=1` on `sddma 0 1 0x16` with the §5.1 order fix = transcription
confirmed; promote by making `sd_read_sector` try DMA(chan1,0x16) with PIO
fallback on rc!=0. If all CON variants fail at CMD accept (rc=-2, CMDSTA
CMDTO), the remaining stock-vs-ours deltas are the FIFOTHD=4/IOCON[9:8]=1
branch (needs a code variant, §2.1) and the OR-word `*(0xF00C1F70)` (U);
next step would be a GDMA register probe, not more blind sweeps. If DMA
completes but FNV mismatches, suspect CON burst/direction bit (0x200) —
try `0x216` before touching chan.

### 5.3 MSDC1 (SD2 @ `0xA0270000`) relevance: none (V negative)

Word `0xA0270000` has **zero hits** in `primary.bin`; no builder caller,
descriptor, or send wrapper references MSDC1. Datasheet §3.17 register map
is identical to MSDC0. The stock MSDC0 ctx cell (`0xF0057CA4`) and descriptor
(`0x100BD834`) describe a single controller. Ignore MSDC1 for promotion.

## 6. Open unknowns (U) and why they don't block the gate test

1. **GDMA channel byte value** (`ctx+0x3C`): no writer in primary.bin code
   (binary-wide searched). Must be in the boot RAM load image. → swept by
   HW test (chan 1, then 2; full 1..16 sweep only if both fail).
2. **Subdesc pointer/fields** (`ctx+0x18`, `ctx+0x21`): same RAM-image
   situation; affects only optional CON bit9 (`0x200`). → `0x216` variant.
3. **`ctx+0x68`, `ctx+0x46`, `ctx+0x40`, `ctx+0x2A/2D`**: read but never
   written in SD code; RAM-image values. `+0x46=0` assumed for SD (V-ish:
   all observed stock behavior on this device is the cardtype-0 path);
   `+0x68/+0x2B` only toggle CON bit2/timeout scaling → `0x12` variant.
4. **Global byte `0xF009A450`** (FIFOTHD=4/IOCON branch) and **OR-word
   `*(0xF00C1F70)`**: RAM cells, no writers found. Default-zero assumption
   matches all PIO-proven behavior; only revisit if gate test fails at CMD.
5. **Helper veneers** `0x10037CA8` (builder single-force check) and
   `0x10037CB8` (channel-base reconstruction, `r5=ret<<16`): literal-pool
   veneers whose targets could not be resolved from file bytes alone.
   Neither affects CMD17 single-block aligned values (cb already 0,
   single already 1; dest/count/CON/start stores are direct).
6. **GDMA register datasheet**: MT6261D v0.4 text has no GDMA chapter
   (§3.12 missing in OCR); channel layout taken from stock stores
   (`+0x10` count, `+0x14` CON, `+0x18` start, `+0x20` ack, `+0x2C` dest),
   consistent with our existing driver.

Driver descriptor note (S): at `0x100BD834`: `0xF00C1F80` (RAM ptr),
`0x12C` (300 — plausible ctx size), then thumb pointers `0x10010A65`
(read1), `0x1000EC0D` (readN), `0x1000EEA9` (write1), `0x1000ED71` (writeN),
`0x1000E9D9` (init `0x1000E9D8`), `0x1000ED41`. This is almost certainly the
registration record from which the RAM ctx image (incl. chan byte) is
materialized at boot.

## 7. Artifacts in `/tmp/opencode/re2/sddma/`

| file | contents |
|---|---|
| `REPORT.md` | this report |
| `msdc_ctx_defaults.csv` | per-field ctx defaults for CMD17 single (writer VA + V/S/U) |
| `cmd_templates.csv` | template words for CMD0/2/3/4/6/7/8/9/12/13/16/17/18/23/24/25/32/33/38/41/42/51/55 |
| `disasm_1000EC0C_read_caller.txt` | read caller fn (BL builder @`0x1000EC24`) |
| `disasm_10011D20_builder.txt` | builder + `0x10011F44` postamble + pools |
| `disasm_10011BA4_gdma_wait.txt` | GDMA-done wait/chunk loop |
| `disasm_10037FBC_cmd_send.txt` | SDC_CMD send wrapper + CSTA check |
| `disasm_sddma.py` | reproducer (capstone 5.0.7) |
| `all_disasm.txt`, `full_sweep.txt`, `disasm_108d0_cluster.txt` | auxiliary dumps used for searches/templates |
