# Lava A3 (MT6261) — Stock FM bring-up + GC6133/GC6153 camera (RE2)

Read-only RE of stock images. Repo untouched. All output in `/tmp/opencode/re2/fmcam/`.

Marks: **V** = byte-verified in disassembly of the named image at the named VA.
**S** = supported (code + datasheet/other-image evidence, one inference step).
**U** = unknown / not in images searched.

## 0. Artifacts, mappings, method

| Artifact | Path | Size | SHA-256 (prefix) | VA mapping |
|---|---|---|---|---|
| primary.bin | `/tmp/opencode/re_work/primary_inventory/primary.bin` | 756,268 | `d05b9e56be81…` | VA = file_off + `0x1000A5B0` |
| ALICE_2 translated | `/tmp/opencode/re_work/alice2_islands/alice2_decomp_translated.bin` | 1,571,040 | `f236ca9051d8…` | VA = dec_off + `0x1024C800` |
| ALICE_2 raw | `…/alice2_decomp_raw_hwstream.bin` | 1,571,040 | `168d08495f38…` | same; BL/BLX bytes differ (retranslation), all disasm below is **translated** |
| sec-main | `/tmp/opencode/re_work/secmain_regen/secmain.bin` | 1,470,428 | `9d303042c11c…` | VA = file_off + `0xF02684CC` |
| dump.bin | `/home/armevox/lava/dump.bin` | 4,194,304 | — | primary VA `0x1008467A` == dump off `0x8467A`, bytes identical **V** |

Method: Capstone Thumb/ARM disasm (`work/dis2.py`), literal-pool census
(u32 LE search over all three images), Thumb-BL/ARM-BL target scanner
(`work/scan_bl.py`, PC = insn+4), straight-line immediate tracking for
camera init streams (`work/extract_tables.py`). Every VA below was
disassembled at that VA in the translated image unless marked S/U.

Headline corrections to prior docs / in-tree firmware (details in §A8/§B7):

1. **fm.c `fm_power_enable()` enables the charger, not FM.** Its PMU
   writes (`0xA0700A00/04/10/24/30` via prim `0x10013FB0`) are the
   CHR handler at alice `0x1024E424`/`0x1024E5E0`; datasheet §2.6.6.4
   defines `0xA0700A00` = CHR CON0 (charger), `…A04` CHR CON1,
   `…A10` CHR CON4, `…A24` CHR CON9 (watchdog), `…A30` CHR CON12 **V**.
   The real FM-walker PMU step is DCL B01 sub-id 8 = VCAMA LDO
   (`0xA0700130`, prim descriptor id8) at 2,800,000 µV (§A5) **V/S**.
2. **FM table CTRL entries 14/15 are not delays.** They stream two
   tuning tables (514 + 546 u16 writes to FM regs 90/91/92) **V**.
   fm.c treats them as `delay(2)/delay(3)` — wrong, chip stays uncalibrated.
3. **FM POLL entries have no timeout in stock** (infinite poll, counter
   wraps) **V**; fm.c times out at 50 ms and then powers off.
4. **Camera ID:** GC6133 = reg `0xF0 == 0xBA`; GC6153 = `(reg0xF0<<8)|reg0xF1 == 0x6153`
   **V**. The “reg 0x61 / 0x53” hypothesis is refuted; public GC6153
   `0xF1=0x53` is the low byte of the same 16-bit compare.
5. **Camera init counts:** GC6133 main init = **99** writes, GC6153 = **134**
   writes (exact, §B5) — supersedes “101 / ~110” in STOCK_RE §6.2.
6. Stock camera SCCB transport as configured (bus byte = 1) is the
   **HW I2C** path (alice dispatch `0x10305228` → prim `0x1004903C`) **V**;
   the SW-bitbang path in the same core is **not** taken in PowerOn **S**.

---

# TASK A — FM (internal FSPI @0xA0260000)

## A1. FSPI literal census (complete)

LE u32 search for `0xA0260000` over primary / ALICE_2 (translated+raw,
identical hits) / sec-main: **V**

| Site VA | dec/file off | User | Verified |
|---|---|---|---|
| `0x1033A868` | dec `0xEE068` | `fspi_write` pool | V |
| `0x1033A898` | dec `0xEE098` | `fspi_read` pool | V |
| `0x1028E3A4` | dec `0x41BA4` | `fspi_reset` pool (2 loads) | V |
| `0xF03AED3A` (sec) | sec off `0x14686E` | unaligned data word in zero region, **no code xref found** | U |

No other FSPI-base literals exist in any image. Primary has **zero**
hits — FM transport lives only in ALICE_2. Full BL-site census:
`fm_fspi_sites.csv` (139 rows: 3 literals + BL hits for
write/read/reset/delays/walker/tune/power wrappers; scanner-verified,
sample contexts hand-disassembled — see §A7).

## A2. FSPI transaction format (V, §A2 pseudocode)

Registers are 16-bit at `0xA0260000+off`. There is no command byte /
address phase on the wire visible to the CPU — framing is entirely
register pokes:

### write — VA `0x1033A854`, dec `0xEE054` **V**
```c
void fspi_write(uint8_t reg, uint16_t val) {   // r0=reg, r1=val
    uint16_t *base = (uint16_t*)0xA0260000;    // pool @0x1033A868
    base[0x04/2] = reg;        // [+4]  = reg
    base[0x08/2] = val;        // [+8]  = val
    base[0x00/2] = 1;          // [+0]  = 1  (trigger)
    while (base[0] == 1) ;     // spin, no timeout in stock
    return 1;
}
```

### read — VA `0x1033A878`, dec `0xEE078` **V**
```c
void fspi_read(uint8_t reg, uint16_t *out) {   // r0=reg, r1=out
    uint16_t *base = (uint16_t*)0xA0260000;    // pool @0x1033A898
    base[0x04/2] = reg + 0x100;                // [+4] = reg|0x100 (read flag in bit8)
    base[0x14/2] = 0;                          // [+0x14] = 0
    base[0x00/2] = 1;
    while (base[0] == 1) ;
    *out = base[0x0C/2];                       // [+0x0C] = result
}
```
Note: stock read entry is `0x1033A878` (`ldr r2,[pc,#0x1C]` → pool
`0x1033A898`). The two `adds r0,#0xFF/#1` are the compiler's `+0x100`.

### reset — VA `0x1028E330`, dec `0x41B30` **V**
32-bit accesses (not 16-bit — fm.c uses REG16, functionally same bits):
```c
void fspi_reset(void) {
    uint32_t *b = (uint32_t*)0xA0260000;       // pool @0x1028E3A4
    uint32_t v = b[0x30/4]; trace(0x4B,"after reset,0xA0260030=%d",v&0xFFFF); // prim 0x1003AF94
    b[0x30/4] = v | 3;  delay_us(200);         // 0x103398F4(0xC8)
    v = b[0x30/4];      trace(...0x30...);
    b[0x30/4] = v & ~3; delay_us(200);
    uint32_t *b48 = b + 0x40/4;                // [+0x48]
    v = b48[8/4];       trace(...0x48...);     // string @0x1028E3E0 "after reset,0xA0260048=%d"
    b48[8/4] = v & ~3;  delay_us(200);
    v = b48[8/4];       trace(...);
    b48[8/4] = v | 3;   delay_us(200);
}
```
Trace strings at `0x1028E3A8/0x1028E3C4/0x1028E3E0`:
`"after reset,0xA0260030=%d"`, `"reset finish,0xA0260030=%d"`,
`"after reset,0xA0260048=%d"` … **V**. Trace call is prim
`0x1003AF94(module=0x4B, fmt, value)` — logging only, omittable in fmprobe.

### delays **V/S**
- `0x103398F4` dec `0xEE0F4`: waits `r0` µs using TOPSM USCNT at
  `0xA0180088` (1 MHz, ×0x455>>10 scaling, guard 0xFFFF equal reads) **S**
  (timer freq per STOCK_RE.md:402; scaling code **V**).
- `0x1033A83C` dec `0xEE03C`: `delay_ms(n) = n × delay_us(1000)` **V**.
  Walker table DELAY val = ms; DELETE val3 = 3 ms, val100 = 100 ms.
- prim `0x100336CC`: scheduler sleep in ms **S** (calls task-delay
  `0x1003D7AE` via `0x1002A380`).

## A3. Init-table walker — VA `0x1026B9B8`, dec `0x1F1B8` **V**

Entry verified: `push {r3-r7,lr}` at `0x1026B9B8`, pool
`0x1008467A` at `0x1026BB18`, loop `i<31`, stride 6. Full pseudocode:

```c
void fm_walker(void) {                                  // 0x1026B9B8
    dcl_b01_cmd4(id8, 2800000);                         // 0x10281330(0x2AB980) @0x1026B9BC
    dcl_b01_cmd2(id8, 1);                               // 0x10292434(1)      @0x1026B9C2
    fspi_reset();                                       // 0x1028E330         @0x1026B9C6
    // clock gate, RMW (not plain write):
    REG32(0xA0010300+0x28) |= (1<<14);                  // 0xA0010328 CLR, bit14  @0x1026B9CA-D4
    fm_delay_ms(1);                                     // 0x1033A83C(1)        @0x1026B9D8

    for (i=0; i<31; i++) {
        e = table + i*6;                               // table @prim 0x1008467A
        w = *(u16*)e;                                  // reg | op<<8
        switch (0xFFFF0007 + w) {
        case 0:  // w==0xFFF9, subtype reg==0xF9: CTRL
            if (e->val == 2) fm_ctrl_tune(0x10083E28, 1);   // @0x1026BA74
            else if (e->val == 3) fm_ctrl_tune(0x1008422C, 2); // @0x1026BA6A
            break;                                     // other vals: no-op
        case 2:  // w==0xFFFB, subtype 0xFB: DELAY
            fm_delay_ms(e->val);                       // @0x1026BA54
            break;
        case 4:  // w==0xFFFD, subtype 0xFD: CHECK_READ
            v = fspi_read(e->mask);                    // mask field holds reg no.
            if (e->mask == 0x83)                       // @0x1026BA3E-52
                global_F005AD44[1] = ((v>>8) != 0);
            // reg 0x62: no store; all: then
            fm_delay_ms(e->val);                       // val is 0 in stock table
            break;
        case 6:  // w==0xFFFF, subtype 0xFF: POLL
            global_F005AD44[0] = 0;
            while ((fspi_read(e->mask) & e->val) == 0) {
                cnt++; if (cnt > 1000) cnt = 0;        // NO delay, NO timeout exit
            }
            global_F005AD44[0] = 1;
            break;
        default: // WRITE (op byte 0x00)
            if (e->mask != 0)
                v = e->val | (fspi_read(e->reg) & e->mask);
            else
                v = e->val;
            fspi_write(e->reg, v);
            break;
        }
    }
    fspi_write(0x9B, 0x0003);
    fspi_write(0x60, 0x0007);
    fspi_write(0x03, 0xF6ED);
    fspi_write(0x15, 0x0D80);
    fspi_write(0x16, 0x0046);
    fspi_write(0x17, 0x092A);
    fspi_write(0x60, 0x000F);
    if (*(u8*)0xF0109C5C == 0)                          // periodic check not running
        timer_register(1, 5000, 0x1027C34D, 0);         // 0x10307650 @0x1026BB00
    *(u16*)(0xF005AD44+2) = 0xFFFF;
}
```
Global struct `0xF005AD44`: byte0 = poll/tune-done flag, byte1 =
reg83-high-byte flag (see CHECK_READ), u16@+2 = saved value (-1 after
init, restored by timer handler), word@+8 = DCL B01 handle/refcount.

### CTRL tune stream — `fm_ctrl_tune(table,mode)` VA `0x1027D6AC`, dec `0x30EAC` **V**
```c
void fm_ctrl_tune(const u16 *t, int mode) {       // t0=t[0], t1=t[1]
    u8 *g = 0xF005AD44; g[0] = 0;
    u16 r7 = 0; int start;
    if (mode == 1)      { start = 0x10; }         // entry14: table 0x10083E28, mode1
    else if (mode == 2) {                         // entry15: table 0x1008422C, mode2
        if (g[1] == 0) r7 = t[2];
        start = 0x0E;
    } else start = 0;
    n = t[1] - t[0] + 3;
    if (n == 0) goto done;
    fspi_write(0x90, 0);
    fspi_write(0x91, t[0]);
    fspi_write(0x90, 0x40);
    fspi_write(0x90, start);
    fspi_write(0x92, r7);
    for (i = 3; i < n; i++) fspi_write(0x92, t[i]);
done: g[0] = 1;
}
```
Tables (prim, **V**): case1 `0x10083E28`, t0=`0x2000`, t1=`0x21FF`,
n=514 (ends exactly at case2 `0x1008422C`); case2 t0=`0x0000`,
t1=`0x021F`, n=546, ends `0x10084670` (10 B before FM table at
`0x1008467A`). Case1 stream writes reg92 = t[3..513] (511 writes +
initial 0); case2 writes t[3..545] (543 + initial r7).
fm.c must implement both streams (1,054 FSPI writes total) — this is
the single largest missing piece in current `fm_init()`.

## A4. Init table dump + expected finals

Verified dump: `fm_init_table.csv` (31 rows, raw hex + decoded op).
Raw format per entry (6 B): `{u8 reg_or_subtype, u8 op(0x00/0xFF),
u16 mask_or_reg, u16 val}` LE, at prim `0x1008467A` file_off `0x7A0CA`,
sha of the 186 B blob is in the CSV generation (bytes in §A3 code).

Symbolic simulation (unknown initial chip state, walker + CTRL +
final writes, §A3 semantics) — expected readbacks for fmprobe:

| Reg | Expected after full walker | Basis |
|---|---|---|
| 03 | **F6ED** | final direct write **V** |
| 15 | **0D80** | final direct write **V** |
| 16 | **0046** | final direct write **V** |
| 17 | **092A** | final direct write **V** |
| 60 | **000F** | final direct write **V** |
| 9B | **0003** | final direct write **V** |
| 21 | **E000** | direct (entry18) **V** |
| 70 | **0040** | direct (entry4) **V** |
| 90 | **0000** | entry17 direct, after CTRL **V** |
| 91 | **0000** | CTRL case2 t0=0 (last CTRL) **V** |
| 92 | **0000** | CTRL case2 last entry t[545]=0 **V** (note: t[544]=0x407E) |
| D8 | **03F0** | direct **V** |
| D9 | **3F04** | direct **V** |
| DA | **0014** | direct **V** |
| DB | **2A38** | direct **V** |
| 6A | **0020** | direct **V** |
| 6B | **0020** | direct **V** |
| 0F | `xxxxx10001010101` (low 11 bits = `0x0455`, mask `0x07FF`) | entry23 masked write; upper 5 bits = initial chip state **V** |
| 61 | `0xx0xxxxxxxxxx10` (known mask `0x9003`, known bits: b15=0,b12=0,b1=1,b0=0) | entries 5,7,8,9,12,13,27,28 masked sequence **V** |
| 62 | CHECK_READ only (entry6) — value is whatever chip returns; stock compares it in timer handler against `0x6250/0x6260/0x6261` (§A3 timer) | U value |
| 83 | CHECK_READ (entry11): global byte1 = (reg83>>8)!=0 | V |
| 84 | POLL bit0 must become 1 (entry10) | V |
| 64 | POLL bit1 must become 1 (entry30, after final 60=0xF… actually poll is last table entry, before final writes) | V |

fmprobe PASS criteria (proposed, §A9): all fully-known regs match
exactly; reg0F low11 == 0x455; reg61 known-mask bits match;
reg84 bit0 and reg64 bit1 seen set during polls (log poll count).

## A5. Power sequence — verification of dec 0xEE5A4 / 0xEE614

Offsets **verified**: dec `0xEE5A4` = VA `0x1033ADA4`, dec `0xEE614` =
VA `0x1033AE14` (Thumb entries, disassembled **V**). But these two
functions contain **no PMU writes at all** — they are audio-path
brackets around the walker. The PMU step is in the walker pre-calls.

### Bracket ON — `0x1033ADA4` dec `0xEE5A4` **V**
```c
void fm_on(void) {  // ctx = 0xF00BAE64 (pool @0x1033AE10)
    if (ctx[1] == 1) return;
    veneer_1030CD0C(1);            // -> sec 0xF035FC1E: bx lr (no-op stub in this build) V
    ctx[1] = 1;
    veneer_1030BA9C();             // -> sec 0xF0307FD6: audio refcount inc (F0094240+0x30)
    ctx[4] = alloc(0xC,0,0);       // prim 0x100435DC
    gpio_set(0x103372C8()==0);     // prim 0x1006010C, pin-byte @0x10083C59
    fm_walker();                   // 0x1026B9B8  <-- PMU+FSPI init happens here
    *(u8*)(ctx[4]+6) = 0;
    audio_state_set(1);            // prim 0x100600EC(1) -> RAM struct 0xF009A290
    if (veneer_1030BA0C() != 0) return;  // -> sec 0xF03059E8: *(F00939D0+0x24)!=0
    veneer_1030C8D4(1);            // -> sec 0xF027D42C
    veneer_1030A9F4();             // -> sec 0xF027D394: byte[F0093A10+2]=1, ret 0xC8
    delay_ms(23);                  // prim 0x100336CC(0x17)
    veneer_1030C8D4(0);
    delay_ms(4);
}
```
Callers (BL census **V**): `0x10252EF6`, `0x1025DEAA`, `0x10290564`,
`0x103C9F7E` — audio/engineer dispatchers that bracket FM ops.

### Bracket OFF — `0x1033AE14` dec `0xEE614` **V**
```c
void fm_off(void) {  // same ctx 0xF00BAE64 (pool @0x1033AE74)
    if (ctx[1] == 0) return;
    r4 = 1;
    while (1) {
        sub = ctx[4];
        if (sub[6] != 0) { sub[4] = r4; delay_ms(5); continue; }  // @0x1033AE22
        r4 = 0; ctx[1] = 0;
        veneer_1030DB24(1);        // -> sec 0xF0305534
        bl_103CADA4();             // FM tail power-off (below) -- VA 0x103CADA4 is in alice tail cluster
        gpio_set(0);               // prim 0x1006010C(0)
        veneer_1030C72C();         // -> sec 0xF035FC14
        veneer_1030C724();         // -> sec 0xF035FC00
        veneer_1030DB24(0);
        veneer_1030BAA4();         // -> sec 0xF0307FEC (refcount dec)
        free(ctx[4]);              // prim 0x1004352C(ctx[4],0)
        ctx[4] = 0;
        audio_state_set(0);        // prim 0x100600EC(0)
        veneer_1030CD0C(0);        // no-op stub
        return;
    }
}
```
Note the `sub[6]` loop: while the sub-struct byte6 is non-zero it
rewrites `sub[4]=1` + delay5 forever — in practice walker sets
byte6=0 in fm_on, so the loop normally falls through immediately.
Isolated as **V** code, semantics of byte6 = U (audio path state).

### Tail power-off — `0x103CADA4` dec `0x17E5A4` **V**
This is the real FM shutdown (called from fm_off bracket and timer):
```c
void fm_power_off_tail(void) {
    if (*(u8*)0xF0109C5C == 0) timer_stop_helper(1);   // 0x1033A5AC(1)
    fspi_write(0x9B, 0x0000);
    fspi_write(0x60, 0x0107);
    fspi_write(0x61, 0x0001);
    for (i=3;i>=0;i--) fspi_write(0x6E, 0);
    fspi_write(0x60, 0x0000);
    fspi_write(0x60, 0x4000);
    fspi_write(0x60, 0x0000);
    REG32(0xA0010318) |= (1<<14)   // SET reg: re-gate FSPI clock (RMW in stock)
    dcl_b01_cmd2(id8, 0);          // 0x10292434(0) @0x103CAE02
    *(u16*)(0xF005AD44+2) = 0xFFFF;
}
```

### PMU step (in walker, before FSPI reset) **V code / S identity**
```c
// 0x10281330(value):  param = {u8 id=8, u32 value};  DCL dispatch(handle, cmd=4, &param)
// 0x10292434(on):     param = {u8 id=8, u32 on};     DCL dispatch(handle, cmd=2, &param)
// handle from prim 0x1003B1CC(device=0xB01) cached at [0xF005AD44+8]+1 check
// dispatch itself: prim 0x1003B1C0 -> bx *(0xF008CB04)  (RAM function ptr, set at runtime)
walker: dcl_cmd4(id=8, 2800000); dcl_cmd2(id=8, 1);
```
Identity of id8: prim PMU descriptor table at `0x100665E0` lists
`{id, addr}` pairs including `{8, 0xA0700130}` **V**; datasheet
`0xA0700130` = VCAMA CON0, `0xA0700134` = VCAMA CON1 **V** (datasheet
§2.6.6.1, lines 5702/5767). Camera wrappers use the identical
id=8 / 2,800,000 µV pair (`0x102BE0D8` generic, called from
`0x102FAD5C` with r0=8, r1=0x2AB980) **V**. So stock FM init enables
the VCAMA LDO rail at 2.8 V — whether that rail electrically feeds
the internal FM receiver, shares a regulator core, or is a stock
quirk copied from the camera driver is **U**; replication must do
exactly what stock does (enable id8) regardless.

**Refuted:** the `0xA0700Axx` sequence in current fm.c. That is the
CHR (charger) handler: alice `0x1024E424` (slot in the vtable at
prim `0x1007C960`, entry `0x1024E425`) + trigger `0x1024E5E0`, both
writing only via prim helper `0x10013FB0` whose base pool is
`0xA0700A00` (`0x10013FD4`) **V**. Datasheet CHR CON0 bits15-12 =
VCDT HV threshold, bit4 = CHR_EN, bit3 = CSDAC_EN etc. match the
handler's fields exactly. Enabling it from fmprobe would enable
the charger DAC/watchdog — do not replicate. (fm.c's version also
drops the handler's conditional `bit5 of CHR CON0` guard at
`0x1024E484` and its reg04/reg00 table-driven writes — moot once
the whole sequence is removed.)

Direct-register equivalent of DCL id8 enable for bare firmware
(proposed, **S**): datasheet VCAMA CON0 reset `0x0412`
(bit10 NDIS, bit4 ?, bit1 ON_SEL), CON1 reset 0 (CAL=0 ⇒ nominal
2.8 V). cam9-proven prefix in firmware/main.c (`|=0x0801`) sets
bits 11+0. fmprobe should read CON0/CON1 before/after and set
`0x0801` (and log status bit15), rather than inventing CHR pokes.
Exact DCL set-voltage bit pattern for 2,800,000 µV is inside the
RAM dispatch target (`*(0xF008CB04)`, sec-main) — **U** statically.

## A6. Timer handler (periodic FM health check) — `0x1027C34C` **V**
```c
void fm_timer_cb(void) {  // re-registered every 5000 (units of 0x10307650) by walker
    timer_helper(1);                       // 0x1033A5AC
    v = fspi_read(0x62);
    if (v==0x6250 || v==0x6260 || v==0x6261) goto rereg;
    *(u8*)0xF0109C5C = 1;
    saved = *(s16*)(0xF005AD44+2);
    fspi_reset(); bl_103CADA4_tailpiece(); fm_walker();
    *(u16*)(0xF005AD44+2) = saved;
    setter_1033A4D8(saved);
    *(u8*)0xF0109C5C = 0;
rereg: timer_register(1, 5000, 0x1027C34D, 0);
}
```
This explains expected reg62 values: healthy chip reads
`0x6250/60/61` at reg0x62 in stock's judgement. fmprobe should log
reg62 after init — a strong PASS signal independent of the finals
table. (Do **not** implement the timer in bare fmprobe initially;
just log reg62.)

## A7. Every FM driver function found

Literal/transport core (**V**):
- `0x1033A854` dec EE054 fspi_write; `0x1033A878` dec EE078 fspi_read;
  `0x1028E330` dec 41B30 fspi_reset; `0x103398F4` dec EE0F4 delay_us;
  `0x1033A83C` dec EE03C delay_ms×1000.
- Getter stub between write/read at `0x1033A86A` (8 B, reads byte at
  `0xF039097C+0x98`) — role U, not FSPI data path.

Walker/tune (**V**):
- `0x1026B9B8` dec 1F1B8 fm_walker (31-entry table + finals).
- `0x1027D6AC` dec 30EAC fm_ctrl_tune (regs 90/91/92 streams).
- `0x1027C34C` dec 2FB4C fm_timer_cb (reg62 health + reinit).
- `0x1026B988`/`0x1026B8xx` helpers: reg65 read-modify-write
  (volume/step, called from walker-adjacent code at `0x1026B994/B0`) **V**.
- `0x1033A4D8`+`0x1033A4F0`: reg65/reg69 setter (reads reg65, merges
  4 bits from board table at prim `0x10083C78`, writes reg65, sets
  reg69 bit0) **V** (entry `0x1033A4F0` push).
- `0x1033A97E`/`0x1033A99C`: reg61 bit14 clear/set helpers **V**.
- `0x1033ABD4`: FM setter using ctx `0xF00BAE64` + `0x1033A4D8` **V**.
- `0x1033AD88`: calls tail reg61-bit helper `0x103CAEE2` then
  `0x1033ABD4` if saved s16 at `0xF005AD46` != -1 **V**.

Power brackets (**V**): `0x1033ADA4` dec EE5A4 fm_on,
`0x1033AE14` dec EE614 fm_off, `0x103CADA4` dec 17E5A4 tail power-off,
`0x10281330` dec 5B30 DCL cmd4 wrapper, `0x10292434` dec 15C34 DCL
cmd2 wrapper (also called from tail power-off).

Tail cluster (dec 17Dxxx–17Exxx, engineer-mode FM) (**V** sites in
`fm_fspi_sites.csv`): `0x103C9F54` reg61 bic helper, `0x103C9F7A`
FM command dispatch (calls fm_on … fm_off bracket, sub-ops 1–6),
`0x103CAE32` seek/tune loop (regs 63/6A/82), `0x103CAF66` reg82
reader, `0x103CAEE2` reg61 bit4 setter, `0x103CAF4C` reg63 bit2
setter. Exact sub-op semantics beyond the cited FSPI writes: **S/U**.

Sec-main veneer targets of the brackets (**V** addresses, **U**
names): `0xF035FC1E` (no-op stub), `0xF0307FD6/FEC` (refcount pair
on `0xF0094240+0x30`), `0xF03059E8` (state getter),
`0xF027D42C/D394` (audio route), `0xF0305534`, `0xF035FC00/14`.

## A8. fm.c (in-tree) vs stock — discrepancies to fix

File: `firmware/hal/fm.c` (read-only review).

1. **Wrong PMU domain (critical):** `fm_power_enable()` writes CHR
   regs `A0700A00/04/10/24/30` (see §A5 refutation). Remove entirely;
   replace with VCAMA id8 equivalent (`A0700130 |= 0x0801`, log
   CON0/CON1 + status bit15) **S**. Also `fm_power_off()` CHR clears
   must go; use tail power-off (§A5) + VCAMA disable.
2. **CTRL entries wrong:** entries 14/15 implemented as delays.
   Must stream case1/case2 tables to reg92 (with 90/91 prologue)
   **V** — embed tables extracted from prim `0x10083E28/0x1008422C`
   (u16 arrays; .bin/CSV for FM tune tables are *not* in the
   required deliverable list, but the ranges above are exact).
3. **POLL timeout wrong:** stock polls forever (counter wraps at
   1000, no delay between reads). fm.c 50 ms timeout + power-off on
   failure hides a dead chip as “init failed” and loses the poll
   diagnostic. fmprobe should poll with a generous bound (e.g.
   2 s) but **report** timeout distinctly, not power off **S**.
4. **Order wrong:** fm.c does power → clock → reset → table.
   Stock walker: DCL power → **FSPI reset** → clock CLR bit14 →
   delay 1 ms → table **V**. (fm.c also does an extra `fm_delay(500)`
   with no stock counterpart in the walker — harmless, remove.)
5. **Clock gate:** stock RMWs `0xA0010328` |= bit14; fm.c assigns
   `(1<<14)`. Functionally equivalent for a write-1-to-clear strobe
   **S** (mt6261.h: CLR at +0x328, SET at +0x318). Keep assign, or
   RMW to match stock — either is defensible; log readback of
   CTL2 (`0xA0010308`) in fmprobe (main.c already does this).
6. **Power-off incomplete:** fm.c only clears 2 CHR bits + clock SET.
   Stock tail (§A5) writes regs 9B/60/61/6E, cycles 60, gates clock,
   DCL-disables id8, resets global+2. Implement tail **V**.
7. **Missing finals check:** fm.c returns 1 iff both polls seen;
   it does not verify the direct-write finals (§A4) or reg62 health
   values (`0x6250/60/61`). fmprobe must read back the §A4 list.
8. **fspi_reset width:** stock uses 32-bit at +0x30/+0x48; fm.c REG16
   is bit-equivalent **S** — keep, but add the 4×200 µs delays
   (already present) and drop trace calls.
9. **Delay units verified:** fm.c GPT4 µs delays for table
   DELAY/POLL spacing are correct in units (§A2); polarity of the
   poll loop (no delay) differs — see #3.

## A9. Proposed fmprobe sequence (exact, for firmware implementation)

Prerequisite firmware changes (in `hal/fm.c`, not done here):
remove CHR power, add VCAMA enable/disable direct equivalent,
implement CTRL streams, implement tail power-off, add poll-count
logging. Then console sequence (existing commands in main.c):
```
fmprobe
```
which should internally do, in order:
```
log PRE  PMU VCAMA CON0/1 (A0700130/34), CHR CON0 (A0700A00, for ref), CTL2 (A0010308), FSPI+30/+48
VCAMA |= 0x0801; delay 5ms; log POST-PMU CON0/CON1 (status bit15)
REG32(A0010328) = 1<<14   [after reset, per stock order below]
fspi_reset()              [stock order: reset BEFORE clock; do reset first]
```
Correct stock order (walker) is: DCL power → fspi_reset → clock → 1 ms → table. So:
```
1. VCAMA enable (above); delay 5 ms
2. fspi_reset()
3. REG32 0xA0010328 = 1<<14; delay 1 ms
4. 31-entry walker with real CTRL streams; polls: log count, bound 2 s, no power-off on timeout
5. final writes 9B/60/03/15/16/17/60 (already in fm.c)
6. readback: regs 03,0F,15,16,17,21,60,61,62,64,6A,6B,70,83,84,90,91,92,9B,D8,D9,DA,DB
   compare vs §A4 table; print PASS/FAIL per reg + reg62 health (6250/6260/6261?)
7. END fmprobe rc=0 iff all fully-known finals match AND polls succeeded
```
Manual console equivalent with existing commands (before fm.c fixes,
for diagnosis only — will fail CTRL finals):
```
fmprobe        (logs PMU A0700Ax pre/post + r60/r64/r84; CHR writes are the bug)
fmstat         (18 regs)
fmr 62         (health: expect 6250/6260/6261 if chip alive)
fmr 84         (expect bit0 set)
fmr 64         (expect bit1 set)
```
Do not run `fmw` writes until VCAMA-only power is in place.

---

# TASK B — Camera GC6133 / GC6153

## B1. Architecture

- SCCB register/read wrappers (alice, dev0): write
  `0x1030638C` dec `0xB9B8C` → core `0x102CB004`; read
  `0x10305E88` dec `0xB9688` → core `0x102CAEA8` **V**.
  Both wrappers just shuffle args (write: r2=val,r1=reg,r0=0;
  read: r1=reg,r0=0) — see disasm in work notes.
- Register device: `0x102BE138` (dev, slave, addr_w, data_w, speed)
  fills DCL device struct at RAM `0xF014AFCC+dev*12+4`: speed@+8,
  addr_w@+10, data_w@+11, slave@+12, flag@+13=1; then (bus!=2)
  registers HW device via `0x102CB3C8` → handle with `0x50000000`
  tag stored @+4 **V**. PowerOn calls it as
  `(0, 0x80, 1, 1, speed=100)` **V** — so addr/data widths are 1/1
  in the *device struct*, slave write byte `0x80` (7-bit `0x40`).
- Set slave: `0x102BE1DC(dev, slave)` stores `slave&~1` @+12 and,
  if bus byte `[0xF014AFCC]==1`, dispatches cmd `0x90C` to
  `0x10305228` **V**.
- Pin/bus init: `0x102BE114` → `0x102CAF7C` with DCL pin ids
  171/172 (= GPIO43/GPIO44 + 128, prim board bytes at
  `0x10083C66/67` = `0xAB/0xAC`) **V/S**, bus arg = 1, delay count
  `0xA0` stored @ struct+0x3C. Bus byte `[0xF014AFCC]` becomes 1.
- Core dispatch `0x102CB004` (write) / `0x102CAEA8` (read):
  - `bus==1` → **HW path**: build stack buffer
    `[reg, val...]` / `[reg]`, call dispatch `0x10305228`
    (cmd `0x903` write, `0x904` read, `0x905/906` combined) which
    calls prim transfer `0x1004903C` then poll-wait `0x10049200`.
  - `bus!=1` → **SW bitbang path**: start `0x102F33BC`, send bytes
    via `0x102F3E5C` (ACK-checked), stop `0x102F3568`, **4 retries**
    on NACK. Read path additionally does stop+restart if
    struct flag@+9==0, then recv via `0x102D53A0`.
  Camera PowerOn sets bus=1 → HW path **S** (code V, pin-id mapping S).

### Prim HW transfer `0x1004903C` + divider `0x100454A0` (V)
Divider (called from dispatch `0x1030529E` with speed word):
loop presc 1..8, div = (12999 + 2·speed·presc)/(2·speed·presc);
for speed=100: presc=2 ⇒ div=33 ⇒ store presc-1=1 @dev+8,
div-1=32 @dev+9, mode TX @dev+3=0. RX loop (second word) caps
presc at 8 ⇒ presc-1=7 @dev+10, div-1 @dev+11 (masked to 3 bits
in transfer). This matches firmware i2c.c TIM20/TIM48 fields
**V** (numbers recomputed here from the loop bounds).

Transfer register sequence (base `0xA0120000`, datasheet §3.10):
```
[+0x38] = 1                       // FIFO ADDR CLR
[+0x0C] = 15                      // INTR STAT clear bits0-3 (write-1-to-clear)
[+0x08] = (x & ~4) & ~2 | 1       // INTR MASK: mask all, then enable bit0
[+0x20] bits5:0  = elem9 (32)     // STEP_CNT_DIV-1  \
[+0x20] bits10:8 = elem8 (1)      // SAMPLE_CNT_DIV-1 } TIMING, other bits preserved
[+0x18] low byte = arg (1)        // TRANSAC LEN, high byte preserved
TX (elem3=0):
  [+0x48] bit0 = 0                // HS_EN=0
  [+0x10] bit1 = 0                // RS_STOP=0 (STOP, not repeated-start)
  [+0x1C] low = elem2-1 if elem2!=0   // DELAY_LEN (not in i2c.c; elem2=0 for camera -> skipped)
RX (elem3=1):
  [+0x48] bits10:8 = elem11 & 7   // HS_STEP_CNT_DIV (masked-0 in practice)
  [+0x48] bits14:12 = elem10 & 7  // HS_SAMPLE_CNT_DIV (=7)
  [+0x48] bit0 = 1                // HS_EN
  [+0x10] bit1 = 1                // RS_STOP=1 (repeated start for combined xfer)
tail (both):
  [+0x10] &= ~0x10; &= ~4         // DIR_CHANGE=0, bit2=0
  [+0x04] low = slave&~1 (write) or slave|1 (read), high preserved
  [+0x14] = transfer length (bytes, excl. slave addr)
  TX: push each byte to [+0x00] DATA PORT FIFO
  [+0x24] = 1                     // START (auto-deasserts)
  return immediately (async)
```
Completion poll is in **prim `0x10049200`** (called by dispatch
right after transfer): spin on `[+0x0C] bit15 == 1` **V**.
Datasheet INTR STAT defines bits 0..4 (TRANSAC_COMP=0, ACKERR=1,
HS_NACKERR=2, ARB_LOST=3, TIMEOUT=4) and does **not** document
bit15 — bit15-as-done is stock-code semantics **V**, datasheet
**U**. ACKERR (CONTROL bit5 / INTR STAT bit1) is **not checked**
anywhere in the HW path (transfer, dispatch `0x10305228`, or
`0x10049200`) — a NACKed HW write looks successful; only the
returned ID byte (FIFO garbage if no slave) reveals absence.
This is exactly the cam9 artifact mode. SW path, by contrast,
checks ACK per byte and retries ×4 **V**.

Datasheet reg map (§3.10): DATA `+0x00`, SLAVE_ADDR `+0x04`
(bit0 = direction), INTR_MASK `+0x08`, INTR_STAT `+0x0C`,
CONTROL `+0x10`, TRANSFER_LEN `+0x14`, TRANSAC_LEN `+0x18`,
DELAY_LEN `+0x1C`, TIMING `+0x20`
(half-pulse = (step+1)(sample+1)/13 MHz), START `+0x24`,
FIFO_STAT `+0x30`, FIFO_CLR `+0x38`, IO_CONFIG `+0x40`,
HS_MODE `+0x48` **V** (datasheet text lines 37391+).

## B2. SCCB transfer sequences (pseudocode)

HW reg write (stock, dev0, slave 0x80, 1-byte reg + 1-byte val):
```
buf = [reg, val]; len=2
dispatch_903: -> prim_4903C(mode=TX, buf, len=2, addr_w=1, data_w=1)
              -> poll STA0C bit15 (no ACK check, no retry)
```
HW reg read (stock):
```
write phase: buf=[reg], len=1 (mode TX, RS_STOP=0 per i2c.c/stock TX branch)
read phase:  mode RX, len=1, slave|1, RS_STOP depends on combined-xfer flag
             (dispatch cmd904 is a standalone read; cmd906 is write+read combined
              with DIR_CHANGE in mode4 path -- not used by SCCB reader wrapper)
pop DATA[0] -> return byte (0 if FIFO empty/garbage if NACK)
```
Note: stock SCCB reader (`0x102CAEA8` HW branch) issues the reg
write and read as **two dispatch calls** (cmd 0x903 with
`subs r1,#4` → 0x903? at `0x102CAEF8` then cmd 0x904 at
`0x102CAF06`) unless flag@+9 set, in which case both use
sp+4 buffer — i.e. no repeated-start guarantee in the common
path **V**. GC sensors hold the reg pointer across STOP, so this
works; cam10 must not assume repeated-start either.

SW path (for completeness, not taken with bus=1):
```
start: SCL/SDA pin-obj seq: (SCL: modeF=0,delay)(SDA: modeF=0,delay)
       (SDA: mode3=0,delay)(SCL: mode3=0,delay)(SDA: mode2=0,delay)(SCL: mode2=0,delay)
send(byte,width=1): for bit7..0 of (byte<<width?) drive SDA/SCL via pin objs,
       then SDA=1, read ACK bit into OR-accumulator; return ack_or
stop:  (SCL2=0,d)(SDA2=0,d)(SCL3=0,d)
write: retry4 { start; if send(slave&~1,1) ack && send(reg,addr_w) && send(val,data_w) break; }
read:  retry4 { start; send(slave&~1); send(reg); [stop+start if flag];
                send(slave|1); val=recv(width); stop; }
```
Pin-object calls are prim `0x1003A648(pinobj, mode, val)` with a
delay loop of `[struct+0x3C]` empty iterations after each —
exact GPIO bit order is inside that generic helper, **U** beyond
the START/STOP/ACK structure above (which is V from `0x102F33BC` /
`0x102F3568` / `0x102F3E5C` / `0x102D53A0`).

## B3. Camera power (V) — see also `cam_power_seq.md`

Wrapper `0x102FAD28` (push at `0x102FAD28`):
```c
void cam_power_wrapper(u8 devid, int on) {
  if (on == 1) {
    gyro_mode_pins(0x1B,1); (0x1C,1); (0x1D,1); (0x1E,1);   // GPIO27,28,29,30 via prim 0x10040538
    sccb_pin_setup_BE114(1,1,1,0xA0);                       // -> 0x102CAF7C, pins 171/172, bus=1
    dcl_vcama_enable_id8_2800000();                         // 0x102BE0D8(id8,2800000)
  } else {
    dcl_vcama_disable_id8();                                // 0x102BE0AC(8)
    gpio_pinbyte_set(devid, 1);                             // 0x10316814(devid,1) CMPDN=1
  }
}
```
VCAMA direct equivalent: `REG16(0xA0700130) |= 0x0801` (CON0 bits
11+0, datasheet §2.6.6.1; CON1 CAL=0 reset = nominal 2.8 V for
DCL 2,800,000 µV **S**). This is the same register cam9/cam10
already pokes — keep it, and log CON0 status bit15.

GC6133 PowerOn `0x102B21F4` / GC6153 PowerOn `0x102B2C28`
(identical except struct ptr, candidate table, ID compare):
```
trace(0x0F, fmt)                                  // prim 0x1003AF94
GPIO_mode(26,1); delay_ms(5)                      // CMPDN pin (26) mux
cam_power_wrapper(byte[*struct], 1)               // struct: 0xF0108830 / 0xF010885C
byte[struct-0x20+4] = 1                           // 0xF0108810+4 / 0xF010883C+4
sccb_register(0, 0x80, 1, 1, 100)                 // BE138, stack speed=100
delay_ms(5)
[0xA0420000] |= (1<<29)                           // CAM block (pool @0x102B22E8 / 0x102B2D28)
delay_ms(40)                                      // 0x28
CMPDN(dev,0); delay_ms(2); CMPDN(dev,1); delay_ms(5); CMPDN(dev,0); delay_ms(1)
GPIO_mode(27,1); (28,1); (29,1); (30,1)           // 29=MCLK mux; NO divider/freq code anywhere (negative, V-by-search)
for (idx=0; ; idx=(u8)(idx+1)) {
   sccb_set_slave(0, table[idx])                  // table RAM: 0xF005ABF0 / 0xF005AC04
   delay_ms(1)
   id = read8(0xF0)                               // GC6133
   // GC6153: id16 = read8(F0)<<8 | read8(F1); compare 0x6153
   if (match) { swap table[0]<->table[idx]; break; }
   if (idx==0xFF) break;                          // byte wrap exit
}
trace(0x0F, fmt, id); return id;
```
CMPDN helper `0x10316814(devid, level)`: pin byte from prim board
struct (`0x10083C65` load in that function — GPIO26 in board
terms per STOCK_RE §13.5) via prim GPIO setter `0x102D535C` **V/S**.
MCLK: only the GPIO29 mode-1 mux is in stock; no CMMCLK divider
register writes exist in either corpus (searched A0420000 sites:
PowerOns + `0x1027D520` cluster) — leave HW default **S**.

PowerOff: GC6133 `0x102B23AC` (standby `0x102B21B8`: if enabled
write FC=1,F1=0; then `0x1030FA38(dev,0)`, delay1, CMPDN(dev,0);
then wrapper off + `0x102B14C8(0)`), GC6153 `0x102B2DF8`
(standby `0x102B2C08`: `0x1030FA38(dev,0)`, delay1, CMPDN(dev,1);
then wrapper off) **V**. Note the CMPDN polarity difference
between the two standby functions — replicate per-sensor if
implementing power-off.

## B4. Sensor ID criteria (V)

| Sensor | Stock read | Compare | Public cross-check |
|---|---|---|---|
| GC6133 | `read8(0xF0)` @`0x102B22A2`, cmp `0xBA` @`0x102B22A8` | `F0 == 0xBA` | GC6133 datasheet-index ID 0xBA (gated doc) — consistent **S** |
| GC6153 | `read8(0xF0)<<8 \| read8(0xF1)` @`0x102B2CD8-E4`, cmp lit `0x6153` @ pool `0x102B2D30` | `F0:F1 == 0x61:0x53` | Public GC6153 ID reg `0xF1=0x53` = low byte ✓; `0xF0=0x61` ('a') is the high byte |

The task hypothesis “GC6153 reg 0x61/0x53?” is refuted as a
register address — `0x61`/`0x53` are **values** in regs F0/F1.
Candidate slave table initial contents are RAM-initialized
(`0xF005ABF0`/`0xF005AC04`, no flat-image literal found) — **U**;
stock tries candidates in table order starting with the default
`0x80` registered at BE138 time, so cam10 trying `0x80` then
`0x82` (current code) covers the plausible set.

## B5. Init tables (extracted, byte-exact)

Files: `gc6133_table.bin` (198 B, sha256 `987dd495…`),
`gc6153_table.bin` (268 B, sha256 `3385a978…`), each a `reg,val`
byte-pair stream in execution order, plus `*_table.csv` with
call-site VA per pair. Original form in stock is straight-line
code calling writer `0x1030638C`, **not** a memory table — the
.bin is the extracted pair stream (immediates verified by parser
tracking r0/r1 per call site; zero unresolved sites).

- GC6133 init: entry `0x102B1E9C` (`push {r4,lr}`), end
  `0x102B21B6` pop, **99 writes**. FE switches: idx0-2 `FE=A0`×3,
  idx6 `FE=00`, idx26 `FE=10`, idx81 `FE=00`, idx87 `FE=02`,
  idx96 `FE=00`. Bank10 segment idx27–80 (54 writes).
- GC6153 init: entry `0x102B27D4`, end `0x102B2C06` pop,
  **134 writes**. FE switches: idx0-2 `FE=A0`×3, idx7 `FE=00`,
  idx28 `FE=10`, idx29–33 `FE=00`×5 (empty bank-10 excursion —
  no data writes between idx28 and idx34, reproduce verbatim),
  idx34 `FE=10`, idx35 `FE=00`, idx39 `FE=00`, idx122 `FE=02`,
  idx131 `FE=00`, idx133 `FE=00`. Banks: A0 (idx3–6), 00
  (idx8–27), 10 (empty), 00 (idx36–121), 02 (idx123–130:
  regs 01,02,03,04,0A,13,24,28), 00 (idx132: reg F2=03).
- Both share the tail `FE=02; 01=01; 02=02; 03=20; 04=20; 0A=00;
  13=10; 24=00; 28=03; FE=00; …` **V**.
- Triple `FE=A0` at entry of both is verbatim stock (3 identical
  writes) — keep in cam10 table replay; do not dedupe.

Writer `0x1030638C` dec `0xB9B8C`: `r2=val, r1=reg, r0=0;
bl 0x102CB004` **V**. There is no delay between table writes in
either init function (no delay calls in the ranges) **V**.

## B6. i2c.c / cam10 (in-tree) vs stock — discrepancies

Files: `firmware/hal/i2c.c`, `firmware/main.c` cam9/cam10.

1. **i2c.c transfer fields are correct** for the HW path
   (EN38=1, STA0C=15, CTRL08 mask, TIM20 32/1, TIM18=1, slave
   low-byte RMW, LEN, DATA push, START, STA0C bit15 poll) — all
   **V** against prim `0x1004903C` above, including the
   clear→set double-poll (stock polls set-only after a
   semaphore; i2c.c's clear-first guard is a safe improvement **S**).
   Missing vs stock: DELAY_LEN `+0x1C` write when elem2≠0
   (elem2=0 for speed-100 camera device → skipped in stock too) **V**.
2. **RX HS fields:** i2c.c sets RXCFG48 bits14:12=7, bits10:8=0,
   bit0=1 — matches stock RX branch with elem10=7, elem11&7=0 **V**.
3. **No ACKERR check (both stock and i2c.c):** cam10 must treat
   “done” as “transaction ended”, not “slave ACKed” — decision
   tree in §B8 handles this **V**.
4. **cam10 pin groups:** stock HW path uses GPIO43/44 DCL pins
   171/172 for the SCCB bus object **and** GPIO27–30 mode1 in the
   power wrapper. cam10 groups A (43/44) / B (27/28/30) both-exclusive
   is a reasonable diagnostic split, but stock sets **both**
   (27–30 mode1 in wrapper, 43/44 via pin-object setup) — if cam10
   group B alone fails, retry with both muxes active **S**.
5. **cam10 PowerOn prefix** (VCAMA `|=0x0801`, CMPDN pulse
   1-5ms-0-2ms-1-5ms-0-1ms, CAM bit29, GPIO27–30 mode1, 20 ms wait)
   matches stock order except: stock does CMPDN=0 first (after
   40 ms), cam9/10 drive GPIO26=1 first then pulse — polarity of
   the first edge differs **V** (see §B3). Also stock delays are
   5/40/2/5/1 ms; cam10 uses 5/5/2/5/1 + 20 ms settle — close, keep
   stock numbers in cam10-v2 **S**.
6. **ID reads in cam10** (`0xF0`/`0xF1` at slave `0x80`, wrong-slave
   `0x82` control, no-start control, STA waveform sampling) are
   the right diagnostic; add the GC6153 16-bit compare
   (`F0==0x61 && F1==0x53`) as an explicit PASS line **V** (§B4).
7. **Speed:** stock speed word 100 → TIM20 as in i2c.c. Do not
   change dividers in cam10; a stuck-low SDA will look identical
   at any speed **S**.

## B7. Proposed cam10 command sequence (exact)

```
cam10
```
Revised internal sequence (firmware change in main.c/i2c.c):
```
1. Save MODE3/MODE5/DIR0/DOUT0.
2. VCAMA: REG16(PMU+0x130) |= 0x0801; log CON0/CON1 (expect status bit15=1 after ~ms).
3. GPIO26 mode1 (MODE3 bits11:8=1), DOUT=1; delay 5ms.
4. REG32(0xA0420000) |= 1<<29; delay 40ms.            // stock 40, not 5
5. CMPDN: 0; 2ms; 1; 5ms; 0; 1ms.                     // stock polarity/order §B3
6. GPIO27,28,29,30 mode1; delay 20ms.                 // MCLK=29 mux, no divider
7. Clock gate: REG32(CONFIG+0x324) = 1<<6.            // CTL1 I2C bit6 (stock i2c.c already)
8. Group A (43/44 mode1, 27/28/30 mode1 kept per stock §B6.4):
     cases W80, R80_F0, W80_F1, R80_F1, W82, R82, NOSTART   (existing cam10_case)
   Group B (43/44 GPIO, 27/28/30 mode1): same cases.
9. ID verdict lines (new):
     GC6133 if F0==0xBA; GC6153 if F0==0x61 && F1==0x53; else NO-ID
10. Restore saved mux/dir/dout.
```
Decision tree (from RESEARCH §11, now with ACK semantics §B1):
- clear→set on correct slave only + ID match → sensor present, proceed to table replay.
- clear→set on all incl. wrong slave + no-start → FIFO/STA artifact (bit15 stuck-set), no sensor evidence.
- never clears → SDA/SCL stuck or bus not driven (check pin mux group, VCAMA status bit15).
- clears but never sets → timeout/clock issue (check I2C clock gate bit6, TIM20).
- sets but ID garbage → NACK (HW path ignores ACKERR) → try other pin group / slave 0x82.

After ID PASS, replay the extracted table with `i2c_hw_write(0x80,
[reg,val],2)` per CSV row (respecting FE bank writes verbatim,
including triple FE=A0 and GC6153 empty bank-10 excursion), then
re-read ID regs + a streaming reg (e.g. GC6153 F2 after init-tail
FE=02 writes) to confirm pointer/bank behaviour. Do not replay
tables before ID PASS.

---

## Appendix — key VAs (all translated-image, Thumb unless noted)

FM: write `0x1033A854`, read `0x1033A878`, reset `0x1028E330`,
walker `0x1026B9B8`, tune `0x1027D6AC`, tune tables prim
`0x10083E28`/`0x1008422C`, init table prim `0x1008467A`,
on `0x1033ADA4`, off `0x1033AE14`, tail-off `0x103CADA4`,
timer `0x1027C34C`, DCL wrappers `0x10281330`/`0x10292434`,
CHR handler (refuted for FM) `0x1024E424`/`0x1024E5E0`,
PMU RMW prim `0x10013FB0` (base `0xA0700A00`).

Camera: wrappers write `0x1030638C`, read `0x10305E88`, core
`0x102CB004`/`0x102CAEA8`, register `0x102BE138`, set-slave
`0x102BE1DC`, pin-init `0x102BE114`→`0x102CAF7C`, power wrapper
`0x102FAD28`, GC6133 on `0x102B21F4` init `0x102B1E9C`,
GC6153 on `0x102B2C28` init `0x102B27D4`, prim transfer
`0x1004903C`, divider `0x100454A0`, poll `0x10049200`,
dispatch `0x10305228` (only prim-transfer caller **V**).

Deliverables in `/tmp/opencode/re2/fmcam/`: `REPORT.md` (this file),
`cam_power_seq.md`, `fm_init_table.csv`, `fm_fspi_sites.csv`,
`gc6133_table.bin`, `gc6133_table.csv`, `gc6153_table.bin`,
`gc6153_table.csv`, `work/` (scripts).
