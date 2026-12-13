# Lava A3 (MT6261) — USB stock descriptors / PMU-RTC latch / GPIO+keypad board table

Date: 2026-12-13 · Scope: read-only reverse engineering of stock primary image + EXT bootloader + BROM analogues, diffed against custom firmware (`firmware/main.c`, `firmware/boot/`, `firmware/hal/`, `firmware/services/ui_power.c`, `firmware/dump_main.c`). No repo files edited.

Evidence grades (per `docs/STOCK_RE.md`): **V** = byte-verified in disassembly/bytes this pass, **S** = strong string/literal/analogy evidence, **U** = unknown/not in primary (builder/table in ROM2/secmain, or RAM-filled at runtime).

Artifacts used (read-only):

| Artifact | VA mapping | Size |
|---|---|---|
| `primary.bin` (`/tmp/opencode/re_work/primary_inventory/primary.bin`) | `file_off + 0x1000A5B0` (verified byte-identical to dump slice) | 756,268 B |
| `dump.bin` (`/home/armevox/lava/dump.bin`) | `file_off + 0x10000000` (EXT at `0x10002800`, BL1 at `0x10000800`) | 4,194,304 B |
| `brom.bin` | `0xFFF00000` | 65,536 B |
| `secmain.bin` (`/tmp/opencode/re_work/secmain_regen/secmain.bin`) | `file_off + 0xF02684CC` | 1,470,428 B |
| `alice2_decomp_translated.bin` | `file_off + 0x1024C800` | 1,571,040 B |

Deliverables in this directory: `REPORT.md` (this file), `usb_descriptors.csv`, `usb_descriptors.bin` (200 B exact flash slice `0x10066FA8–0x10067070`, sha256 `66ddffe9bdb5c03181a6da28f6056f9914156eea81d3bc677150a083a46a80b6`), `gpio_board_table.csv` (pins 0–55), `keypad_matrix.csv` (72 indices + END), plus analysis scripts (`analyze*.py`, `gen_deliverables.py`) and `disasm*.txt` logs.

---

## A. USB stock descriptors (composite CDC+MSC, runtime-built)

### A.1 Where the descriptors live — and where they do not (V)

There are **no static device/config/interface/endpoint descriptor byte blobs in primary** (pattern search for `12 01`, `09 02`, `09 04`, `07 05`, `05 24 00` yields only code-stream coincidences; the one `05 24 00` hit at `0x1005D7A0` is inside data/code, not a CDC header blob). Descriptors are **runtime-built by the generic MTK USB9/MUSB stack in ROM2** (secmain/ALICE_2 + primary MUSB helpers) from a compact parameter struct in primary flash at **`0x10066FA8`** plus five UTF-16LE string descriptors immediately following it. The same scheme is used by BROM (table at `0xFFF07D98`, getters at `0xFFF00C90/C94/C9A`, builder copies at `0xFFF00CA8+` into SRAM struct `0x700046B8`), which corroborates the field interpretation below (V-analogy).

No primary, secmain, or ALICE_2 code contains a literal pointer to the string VAs except the struct itself (V: literal scan of all three images for `0x10066FFC/700C/701C/7038/7052`, `0x10066FF0/FF4/FF8` — hits only inside the struct at `0x10066FB8/FC0/FD4/FE0/FE8`). The builder therefore reaches the struct through a base pointer (registered driver struct in RAM), not through literal loads in primary. The EP0/descriptor-serving code itself is in ROM2; primary contains only the generic MUSB endpoint helpers (`0x10023Bxx–0x10024Bxx`, ~40 small functions operating on a driver-context struct passed in `r0`: `[ctx+4]`=EP index, `[ctx+0xC]` low byte=direction/type) and the ISR dispatcher (A.4). **Consequently EP addresses/sizes, `bcdUSB`, `bcdDevice`, class triple, and configuration total length are U from primary alone** — see table in `usb_descriptors.csv` for the per-field grading. Do not fabricate them from the DZ09/custom CDC descriptor (EP1 bulk 64 + EP3IN interrupt 16 is the DZ09/custom convention, S-analogy only).

### A.2 The record struct @ `0x10066FA8` (V bytes, S/U interpretations)

Exact bytes are in `usb_descriptors.bin`. Field-by-field (VA = primary XIP VA):

| VA | Raw | Decoded | Grade |
|---|---|---|---|
| `0x10066FA8` | `19 21 00 00` | byte0=`0x19` (25), byte1=`0x21` (33) | V bytes; S meaning: byte0 is read as an EINT/CIRQ code by four primary helpers + one ALICE_2 helper (below) — i.e. this struct doubles as a DCL device descriptor whose first byte is the device's IRQ/EINT code (25 = `IRQ_USB_CODE` in firmware `mt6261.h`; ADIE-EINT base 33 in the `code-0x21<=0xE` dispatch idiom of `0x1000DF74/0x1003A2D8/0x1003B9F4/0x1003C7C0`). It is **not** `bcdDevice`. |
| `0x10066FAC` | `FD F5 02 10` | ptr `0x1002F5FD` (Thumb) | V. Getter at `0x1002F5FC`: `ldr r0,[pc,#0]; bx lr`, pool at `0x1002F600` = `0xF005860C` → returns `&RAM_word`. |
| `0x10066FB0` | `01 01 00 00` | u32 `0x00000101`, bytes `[01,01,00,00]` | V bytes; U meaning (candidate `bcdUSB` bytes would be `10 01` LE for USB 1.10 — stock is `01 01`; also readable as class=1/subclass=1 byte pair. Unresolved.) |
| `0x10066FB4` | `01 00 8D 0E` | u16[0]=`0x0001`, u16[1]=`0x0E8D` | **V: idProduct=`0x0001`, idVendor=`0x0E8D`** in USB byte order (`8D 0E 01 00` at descriptor offset 8). Getter `0x10013CE1` returns `&0x10066FB4`. No contiguous `8D 0E 03 00` word exists in primary (V: byte search) — stock PID is `0x0001`, distinct from BROM download `0E8D:0003` (PID word `3` at `0xFFF07DAC`) and custom `0E8D:0003`. |
| `0x10066FB8` / `0x10066FBC` | ptr `0x10066FFC` / `8` | (ptr, lenWords) pair 1 | V: `'Lava A3'`, record length 8 words = 16 B |
| `0x10066FC0` / `0x10066FC4` | ptr `0x1006700C` / `8` | pair 2 | V: `'Lava A3'` (2nd copy), 16 B |
| `0x10066FC8` | `02 00 00 00` | u32 `2` | V bytes; getter `0x10013CE9` returns `&0x10066FC8` (pool `0x10013CEC`). Meaning U/S (see below). |
| `0x10066FCC` | `00 80 00 00` | u32 `0x00008000`, bytes `[00,80,00,00]` | V bytes; U byte order: as LE pair (bmAttributes=`0x00`, bMaxPower=`0x80`→256 mA) **or** reversed (bmAttributes=`0x80`, bMaxPower=`0x00`). Wattage unresolved without the ROM2 builder. |
| `0x10066FD0` | `13 00 00 00` | u32 `0x13` (19) | V bytes; U meaning (EP address / string index / maxpacket candidate — no corroboration). |
| `0x10066FD4` / `0x10066FD8` | ptr `0x1006701C` / `14` | pair 3 | V: `'Mass Storage '` (trailing space), 14 words = 28 B |
| `0x10066FDC` | `03 00 00 00` | u32 `3` | V bytes; getter `0x10013CD9` returns `&0x10066FDC` (pool `0x10013CDC`). S: `bNumInterfaces=3` (CDC comm + CDC data + MSC). |
| `0x10066FE0` / `0x10066FE4` | ptr `0x10067038` / `13` | pair 4 | V: `'COM(comm_if)'`, 13 words = 26 B |
| `0x10066FE8` / `0x10066FEC` | ptr `0x10067052` / `13` | pair 5 | V: `'COM(data_if)'`, 26 B |
| `0x10066FF0` | `E1 3C 01 10` | ptr `0x10013CE1` | V: getter → `&VID/PID` |
| `0x10066FF4` | `E9 3C 01 10` | ptr `0x10013CE9` | V: getter → `&field_FC8 (=2)` |
| `0x10066FF8` | `D9 3C 01 10` | ptr `0x10013CD9` | V: getter → `&field_FDC (=3)` |

Getter bodies (each 4 B code + 4 B pool, V):

```c
// 0x10013CD8 (+pool @0x10013CDC):  return (u32*)0x10066FDC;   // &field_FDC
// 0x10013CE0 (+pool @0x10013CE4):  return (u32*)0x10066FB4;   // &VID/PID
// 0x10013CE8 (+pool @0x10013CEC):  return (u32*)0x10066FC8;   // &field_FC8
// 0x1002F5FC (+pool @0x1002F600):  return (u32*)0xF005860C;   // &RAM word (FAC getter)
```

BROM analogue (V): getters at `0xFFF00C90` (return `0xFFF07D98` table base), `0xFFF00C94` (`+0x14` → `&PID` at `0xFFF07DAC`), `0xFFF00C9A` (`-8` → `0xFFF07D90` getter-table head); BROM string pairs `(0xFFF07DD4,8)`=`"comm_if"`, `(0xFFF07DE4,8)`=`"data_if"` with stale header byte `0x26` — exactly the primary `Lava A3` stale-`0x1A` pattern. This confirms (ptr,lenWords) pairs and getter-accessed scalar fields are the MTK builder's input format. It also shows why PID-like scalars are fetched through getters: the builder calls the function pointers stored in the struct (`FF0/FF4/FF8` in primary; `7D90/7D94` in BROM) rather than reading fixed offsets.

**The three scalar candidates, honestly graded:**

- `field_FDC = 3` via getter — **S: `bNumInterfaces`**. Composite CDC-ACM (comm_if + data_if = 2 interfaces) + MSC (1) = 3. No other small integer in the struct fits a count so cleanly, and it is one of only three getter-accessed fields (the builder's "must-fetch" scalars: VID/PID, this, and FC8).
- `field_FC8 = 2` via getter — **U**. Candidates: `bNumConfigurations` (=2 is implausible for this phone), `bDeviceClass=0x02` (CDC class code; plausible if the builder emits device class 2 for a CDC-primary composite), or a "number of device-string pairs" (=2 Lava strings). No primary evidence distinguishes these.
- `field_FCC = 0x8000` — **U** byte order (wattage above). If (bmAttributes=`0x00`, bMaxPower=`0x80`) then bus-powered 256 mA; if reversed, maxPower=0 (self-powered semantics). Custom firmware uses bmAttributes=`0x80`, bMaxPower=50 (100 mA) — different either way.
- `field_FD0 = 0x13` — **U**. No getter points at it; could be an endpoint address (EP3 IN interrupt = CDC notification convention would be `0x83`, not `0x13`), a string index, or a packet-size code. Do not use as an EP assignment without ROM2 confirmation.

### A.3 String descriptors (V, byte-exact)

All five are contiguous after the struct (no padding gaps except the final `FF FF FF FF` at `0x1006706C`). Text VAs are header+2. Record lengths (words) govern; header `bLength` bytes for the two Lava strings are stale (`0x1A` vs actual 16 B) — the builder must use the record word-length, exactly as STOCK_RE §4.2 noted (V: header bytes `1A 03` at `0x10066FFC/0x1006700C` vs record `8`).

| # (struct order) | Header VA | Text VA | bLength byte | Record bytes | Text (UTF-16LE) | Likely USB index |
|---|---|---|---|---|---|---|
| 1 | `0x10066FFC` | `0x10066FFE` | `0x1A` stale | 16 | `Lava A3` | 1 = iManufacturer (S) |
| 2 | `0x1006700C` | `0x1006700E` | `0x1A` stale | 16 | `Lava A3` | 2 = iProduct (S) |
| 3 | `0x1006701C` | `0x1006701E` | `0x1C` ✓ | 28 | `Mass Storage ` (trailing space) | 3 = MSC iInterface (S) |
| 4 | `0x10067038` | `0x1006703A` | `0x1A` ✓ | 26 | `COM(comm_if)` | 4 = CDC comm iInterface (S) |
| 5 | `0x10067052` | `0x10067054` | `0x1A` ✓ | 26 | `COM(data_if)` | 5 = CDC data iInterface (S) |

Note the string-table order puts **Mass Storage before the COM strings**. That is string-index order, **not** proven interface order in the configuration descriptor (the config byte stream is built in ROM2). Interface order CDC-then-MSC vs MSC-then-CDC is therefore **U** from primary; only the count (S: 3) and the interface string set are evidenced. A host would see three interfaces whose iInterface strings are among {`Mass Storage `, `COM(comm_if)`, `COM(data_if)`}.

No langID/string0 descriptor (`04 03 09 04`) and no serial-number string exist in this region (V: bytes at `0x10067038-2` etc. are the COM headers above; the `FF` padding at `0x1006706C` terminates the table). Custom firmware synthesizes string0 + serial `"0001"` itself — stock builder behaviour for index 0 is in ROM2 (U).

### A.4 MUSB ISR `0x1002A740` role (V)

286 B (inventory span `0x1002A740–0x1002A85C`), Thumb. Pseudocode from disassembly (`disasm1.txt`):

```c
void usb_isr(void) {                       // MUSB @0xA0900000, driver ctx in RAM (pool-loaded)
    u8 intrusb = *(u8*)(USB+6);            // INTRUSB
    u8 intrin  = *(u8*)(USB+2);            // INTRIN
    u8 introut = *(u8*)(USB+4);            // INTROUT
    *(u8*)(ctx+4) = 0;
    if (intrusb & 0x04) {                  // RESET (bit2 via lsl #0x1E/bpl)
        sub_1003DD04(0,1); *(u8*)(ctx-0x80) = 0; blx *(fn*)(ctx-0x80+0xC);   // reset handler
    }
    if (intrusb & 0x02) {                  // RESUME (bit1)
        (*(u32*)(ctx-0x90+0xC))++; sub_1003C9D8(0, adr); blx *(fn*)(ctx-0x80+4);
    }
    if (intrin & 0x01) {                   // EP0 IN
        fn = *(fn*)(ctx-0x80+0x10); if (!fn) sub_10043F64(...); blx fn;
    }
    // refresh intrin/introut from ctx+4/ctx+5 shadow if hardware regs already cleared
    for (ep=1; ep<=4; ep++)                // EP1..EP4 IN
        if (intrin & (1<<ep)) {
            fn = *(fn*)(ctx-0x80 + ep*4 + 0x10);
            if (fn) blx fn;
            else { INDEX=ep; sub_1003D934(0, &EP_INCSR, 0, ep, csr); }   // default IN handler
        }
    for (ep=1; ep<=2; ep++)                // EP1..EP2 OUT only
        if (introut & (1<<ep)) {
            fn = *(fn*)(ctx-0x80 + ep*4 + 0x20);
            if (fn) blx fn;
            else { INDEX=ep; sub_1003D934(0, &EP_OUTCSR, 0, ep, csr); }  // default OUT handler
        }
    if (intrusb & 0x80) { sub_1003DD04(0,1); *(u8*)(ctx2)=1; blx *(fn*)(ctx2+8); } // bit7 path
    sub_1003FE9C(0x14);                    // CIRQ EOIOH ack, IRQ 0x14 (DCL USB code)
    *(u8*)(ctx2+2) = 0;
    if (*(u8*)(ctx2+1) == 1) sub_10040A28(0x14);  // re-enable IRQ if ctx flag set
}
```

Key facts (V): stock is **IRQ-driven with a registered-handler table** (per-EP IN handlers for EP1–EP4, OUT handlers only for EP1–EP2, EP0/reset/resume handlers at fixed ctx offsets), falling back to a generic default (`0x1003D934` — itself a veneer into the DCL dispatcher, args `(0, csr_addr, 0, ep, csr_or_flag)`). EP3/EP4 OUT interrupts are never dispatched (only IN loop reaches 4; OUT loop stops at 2) — consistent with EP3 = CDC notification IN (interrupt, IN-only) and EP4 = MSC bulk IN convention, but the actual EP assignments remain U (A.1). DMA: stock enables MUSB DMA (`INCSR2=0xB0`/`OUTCSR2=0x58` sites at `0x10023D96` per STOCK_RE §4.2, V in prior RE; the 23xxx helpers OR `0x90`/`0x48` CSR2 patterns for DMA transfer mode at `0x10023BE4/0x10023C2C`).

**EP0 handling vs custom polled CDC (informational, V for custom code):** custom `hal/usb_serial.c` is CDC-only, polled (`usb_service()`), EP0 state machine in software (`ep0_state` 0=IDLE/1=TX/2=RX_LINE_CODING, `ep0_need_zlp`, `pending_addr` applied on INPKTRDY-clear, `SENTSTALL`/`SETUPEND` recovery, bus-reset re-arm of EP0+EP1+EP2). Stock EP0 is interrupt-driven through the ctx handler table with the hardware doing setup/status sequencing; there is no equivalent software EP0 state machine in primary (its EP0 handler is the ROM2 generic stack). Practical consequence: stock supports the full composite (CDC class requests + MSC BOT/SCSI on separate EPs, DMA) concurrently; custom CDC-only polling trades that for simplicity and cannot expose MSC. PID differs (`0x0001` stock vs `0x0003` custom/BROM), as do strings (custom mfr `Lava`, product `MT6261 USB0`, serial `0001` vs stock `Lava A3`×2 + 3 interface strings, no serial).

### A.5 What `usb_descriptors.bin` is

Exact 200-byte flash slice `0x10066FA8–0x10067070` (struct + getter table + 5 strings + `FF` terminator). It is **not** a host-visible descriptor byte stream — no such contiguous stream exists in flash (descriptors are assembled in RAM by ROM2). `usb_descriptors.csv` is the field-level transcription with VAs and grades.

---

## B. PMU/RTC latch — byte-by-byte verification and diff vs custom firmware

### B.1 Stock functions (all V unless noted)

Commit helper `0x1003BFB8` (V): `strh 1,[0xA0710074]` (RTC_WRTGR), then poll `RTC_BBPU` (`0xA0710000`) bit6 (`lsl #0x19` → sign) until clear. No timeout bound in the helper itself (callers bound retries).

| Function | VA | Role |
|---|---|---|
| RTC power-on orchestrator | `0x10026098` | `bl 0x100269E8; bl 0x10026294; r=bl 0x10029B94(check POWERKEY); if(r==1) bl 0x10029C34(POWERKEY setter); bl 0x100264C4(latch)` — reached via DCL dispatcher `0x1003FF30` case 0 (`bl 0x10026098` at `0x1003FF36`) |
| POWERKEY setter | `0x10029C34` (EXT twin `0x1000684C`) | `POWERKEY1=0xA357; POWERKEY2=0x67D2; commit;` then time-read calls (`0x10038560/384F4/384D4` with IDs `0x1B01/0x1D02`) |
| BBPU latch | `0x100264C4` | `BBPU|=0x430C; commit;` poll bit2 with retry (outer 1000 × inner 10000, rewrite+commit each outer); `PDN1&=~0xE`; `AL_DOW=(AL_DOW&0xFF00)|TC_DOW` under critical section (`blx 0x1000B068/B060`); final commit |
| BBPU unlock-only variant | `0x10026440` | GPIO45 mode0/dir/DOUT setup, then `BBPU=(BBPU|0x4308)&~4; commit` (DCL case at `0x10040046`) — **not** the latch; do not confuse with `264C4` |
| OSC32CON setter | `0x10028CC0` | direct unlock sequence (below) |
| OSC32CON check/apply | `0x10024F48` | if POWERKEY1/2 already `A357/67D2` **and** RTC_CON bit15 clear → skip; else arg = `0x040F` if OSC32CON bit5 set else `0x0407`; `bl 0x10028CC0(arg)` |
| OSC32CON generic setter | `0x10028D14` | preserves OSC32CON bits[15:5], `arg|=preserved; bl 0x10028CC0` |
| ABIST/STRUP_CON2 helper (long) | `0x100281A4` | critical enter; `TEST_CON0(0xA0700F00)|=0x20`; `ABIST_CON1(0xA0700024)` low byte=`0x37`; `STRUP_CON2(0xA0700A88)` low=`0x0D` then `|=0x100`; TOPSM-delay poll loop; `TEST_CON0&=~0x20`; critical exit. **No BL caller in primary** (V: caller scan) — reached via ROM2/DCL vtable (S). |
| ABIST/STRUP_CON2 helper (lean) | `0x10028240` | critical enter; same ABIST `0x37` + STRUP_CON2 `0x0D`+bit8 writes (no TEST_CON0 toggle, no delay); returns ABIST_CON1 bit3; critical exit. Also no primary BL caller (V). |
| PMU init | `0x1000F800` (MAUI) ≡ `0x100040C8` (EXT) | charger/LDO/SPK init incl. `CHR_CON9.TD=3` at `0xA0700A24`, `STRUP_CON0|=8` (THR_HWPDN_EN) at `0xA0700A80`, `STRUP_CON1|=8` (PGDET_DIS) at `0xA0700A84` |
| 26 MHz ungate | EXT `0x100032E0` (V) | `[0xA0730010] |= 0x10` (ANALOG_CG_CLR0, PMU_F26M bit4, RMW), then `bl 0x10004200`. Primary has **no** direct `0xA0730010` bit4 write (V: literal scan — only AUXADC bit2 writes at `0x10045174/45190`); primary PMU access presumably relies on EXT/BL1 having ungated, or on the PMU field helper. |

Register identities cross-checked against DZ09 headers (S for names): `STRUP_CON0 bit4 = RG_USBDL_EN`, `bit3 = THR_HWPDN_EN`; `STRUP_CON2 low = RG_STRUP_FLAG_SEL`, `bit8 = RG_STRUP_FLAG_EN`; `ABIST_CON1 (0xA0700024) low = ABIST_LMON_SEL` (≠ charger WDT); `CHR_CON9 (0xA0700A24) = RG_CHRWDT_TD[3:0]/EN[4]/WR[5]`; `CHR_CON10 (0xA0700A28)` USBDL RST/SET bits 14/15 (DZ09 `PMU_DisableUSBDLMode`); `TEST_CON0 (0xA0700F00) bit5 = RG_CLR_JUST_RST`.

### B.2 Ordered stock pseudocode (suitable for diffing)

```c
// EXT early (0x100032E0, V): ungate PMU 26MHz before PMU/RTC access
ANALOG_CG_CLR0 |= (1<<4);              // 0xA0730010, RMW orr 0x10

// 0x10026098 RTC power-on (V), via DCL dispatcher 0x1003FF30 case0:
sub_100269E8(); sub_10026294();        // U: RTC tick/clock setup (not latch writes)
if (sub_10029B94() == 1)               // POWERKEY1/2 != A357/67D2 (or RTC_CON flag)
    RTC_SetPowerkey();                 // 0x10029C34 (below)
RTC_BBPU_Latch();                      // 0x100264C4 (below)

// 0x10029C34 (V):
POWERKEY1 (0xA0710050) = 0xA357;
POWERKEY2 (0xA0710054) = 0x67D2;
WRTGR_commit();                        // ONE commit after BOTH keys (0x1003BFB8)
sub_10038560(0x1B01,0); sub_100384F4(...); sub_100384D4(...);   // time read/validate tail

// 0x100264C4 (V):
BBPU (0xA0710000) |= 0x430C;           // full-width ORR (no 0xFF mask), key 0x4300 + latch 0xC
WRTGR_commit();
for (outer=0; outer<1000; outer++) {   // 0x7D<<3
    if (BBPU & 0x04) break;            // bit2 set = latched (lsl #0x1D/bmi test)
    for (inner=0; inner<10000; inner++) ;   // 0x2710 delay
    BBPU |= 0x430C; WRTGR_commit();    // rewrite on retry
}
PDN1 (0xA0710058) &= ~0x000E;          // bits[3:1] clear  (NO commit yet in stock)
enter_critical();                      // blx 0x1000B068
AL_DOW (0xA0710040) = (AL_DOW & 0xFF00) | TC_DOW(0xA0710024);
exit_critical();
WRTGR_commit();                        // ONE commit for PDN1+AL_DOW together

// 0x10024F48 OSC32 apply (V), called separately from RTC init:
if (!(POWERKEY1==0xA357 && POWERKEY2==0x67D2 && !(RTC_CON(0xA0710078)>>15&1)))
    OSC32CON_Set( (OSC32CON & (1<<5)) ? 0x040F : 0x0407 );

// 0x10028CC0 OSC32CON_Set(arg) (V): direct unlock, NOT WRTGR-shadowed
OSC32CON (0xA071004C) = 0x1A57; poll BBPU CBUSY(bit6) clear (count 0xFFFF);
OSC32CON = 0x2B68;  poll CBUSY;
OSC32CON = arg;     poll CBUSY;
sub_10028C9C();                        // tail: DCL calls 0x1003FDB8(0xA01)/0x1003FEE4(0x81B)/0x1003BE5C (U detail)

// 0x100281A4 / 0x10028240 ABIST+STRUP (V writes; caller in ROM2, S):
enter_critical();
[0xA0700F00] |= 0x20;                  // TEST_CON0 RG_CLR_JUST_RST (long variant only, cleared at end)
ABIST_CON1 (0xA0700024) = (old & 0xFF00) | 0x37;        // LMON_SEL=0x37 -- NOT PMIC_CTRL9/CHR_CON9!
STRUP_CON2 (0xA0700A88) = (old & 0xFF00) | 0x0D;        // FLAG_SEL=0x0D
STRUP_CON2 |= 0x0100;                                  // FLAG_EN bit8
[0xA0700F00] &= ~0x20;                 // long variant only
exit_critical();

// 0x1000F800 PMU init excerpt (V):
CHR_CON9 (0xA0700A24): TD = 3 (32s)    // low nibble |3, EN/WR handled by charger helpers 0x10004C74
STRUP_CON0 (0xA0700A80) |= (1<<3);     // THR_HWPDN_EN -- stock SETS bit3, does not clear bit4 here
STRUP_CON1 (0xA0700A84) |= (1<<3);     // PGDET_DIS
```

EXT `0x10004644` is the bootloader twin of the 262B4/26098 path (BBPU `=(old&0xFE)|0x4300`, POWERKEY, RTC_CON poll, time-validate retry loop to `0x989680`) — same writes, different grouping (PDN1 bit7 clear there vs bits[3:1] in MAUI `264C4`; V). For custom-FW diffing the MAUI `26098+29C34+264C4` sequence above is canonical.

### B.3 Diff vs custom firmware (`firmware/main.c:175-222,2383-2402`, `dump_main.c`, `services/ui_power.c:825+`)

Custom `rtc_latch_power()` + `main()` tail, line by line against B.2:

| Step | Stock (V) | Custom | Verdict |
|---|---|---|---|
| 26 MHz ungate | EXT: `ANALOG_CG_CLR0 \|= 0x10` (RMW) at `0xA0730010` before PMU/RTC | `ANALOG_CG_CLR0 = ANALOG_CG_PMU_F26M` (plain write `=0x10`, `main.c:2383`) | Same address/bit/value; plain write vs RMW (equivalent if other CLR0 bits are 0; stock AUXADC path separately RMWs bit2 at `0x10045174`). **Minor diff, no missing write.** |
| POWERKEY order | Checked first; set **before** BBPU latch, both keys then **one** commit | BBPU latch first, then POWERKEY1 commit, POWERKEY2 commit (**two** commits, `main.c:201-214`) | **Order/grouping differs.** Functionally proven on HW (each WRTGR commits shadow regs), but byte-for-byte it is not the stock sequence. Missing: the `29B94` conditional check (custom always writes). |
| BBPU value/mask | `BBPU \|= 0x430C` (full ORR, preserves all other bits) | `(BBPU & 0x00FF) \| 0x430C` (masks off high byte first, `main.c:179`) | **Extra write/mask:** custom clears BBPU[15:8] before ORR. If any high bit mattered stock would preserve it. HW-proven harmless on this unit, still a diff. |
| BBPU retry | outer 1000 rewrites × inner 10000 delay, test bit2 | loop 16 tries, each poll CBUSY guard 50000, test bit2 | Different retry constants/structure; same exit condition (bit2). |
| PDN1 | `&=~0xE`, **no commit until after AL_DOW copy** (one shared commit) | `&=~0xE` + own WRTGR commit + poll (`main.c:191-197`) | Same clear mask; extra commit/poll vs stock grouping. |
| AL_DOW:=TC_DOW | `AL_DOW=(AL_DOW&0xFF00)\|TC_DOW` in critical section, before final commit (`0x10026500-26514`) | **Absent** — no RTC alarm/day copy anywhere in `rtc_latch_power` | **Missing write.** Effect: alarm day-of-week register keeps POR/previous value instead of mirroring TC_DOW. Boot/latch unaffected (HW-proven), alarm semantics differ. |
| OSC32CON | Unlock `0x1A57` → poll → `0x2B68` → poll → data (`0x0407`/`0x040F` by bit5) → poll; no WRTGR (`0x10028CC0` via `0x10024F48`) | Direct `OSC32CON=0x040F` + WRTGR commit (`main.c:215-221`) | **Different mechanism + conditional value.** Custom's `0x040F` matches only the bit5-set branch; the unlock keys and CBUSY polls are absent. HW-proven to work (WRTGR shadow path), but not stock bytes. Note firmware comment already flags this ("DZ09 default, unverified in stock" — now verified: stock uses unlock sequence). |
| STRUP_CON2 | low=`0x0D`, then `\|=0x100` (FLAG_EN), under critical section (`281A4/28240`) | `STRUP_CON2=(old&0xFF00)\|0x010D` in one write (`main.c:2401-2402`) | **Match** (same final value; stock does it as two RMWs, custom as one — final register state identical). |
| `0x37` tail write | `ABIST_CON1 (0xA0700024)` low=`0x37` (LMON_SEL) | `PMIC_CTRL9/CHR_CON9 (0xA0700A24)` low=`0x37` (`main.c:2397`) | **Wrong register (confirmed).** Custom's write sets CHR_CON9 TD=7+EN+WR instead of stock ABIST LMON_SEL=0x37. **Missing:** `0xA0700024 |= 0x37` (low byte). Stock CHR_CON9 init is TD=3 in PMU init (`0x1000F800`), which custom does not replicate in the latch tail either (its `0x37` incidentally enables charger WDT with TD=7). Boot works on HW regardless (per prior RE), but this is the clearest byte bug in the tail. Fix candidate: write `0x37` to `0xA0700024` additionally/instead and test — do not change proven sequence blindly. |
| STRUP_CON0 | PMU init **sets** bit3 (`THR_HWPDN_EN`); bit4 (USBDL_EN) handling is DZ09 `PMU_DisableUSBDLMode`, not in MAUI PMU init | **Clears** bit4 (`main.c:2393`), does not set bit3s | **Extra/different:** custom bit4-clear is DZ09-derived (S), stock bit3-sets are absent from custom latch tail (they live in stock PMU init, not replicated). HW-proven in custom; flag as non-stock. |
| CHR_CON10 RST/SET | Stock PMU init clears bits 6/0/4 of `0xA0700A28` (`0x1000F892`); bits14/15 handling is DZ09 | `PMIC_CTRL10=(old&~(1<<15))\|(1<<14)` (`main.c:2394`) | DZ09-derived extra (S), not a MAUI PMU-init write (V). |
| TEST_CON0 bit5 | Long helper toggles `0xA0700F00` bit5 around ABIST writes | Absent | Missing (only in `281A4` variant; lean `28240` also omits it, so stock itself has both forms — U which runs at boot). |
| PMU init block | Full charger/LDO init (`0x1000F800`: LDO_CON0, VIBR/VMC SS_BYPASS, VCORE, CHR_CON0/1/4/5/9/10/11/12, STRUP_CON0/1, SPK_CON3/6) | Not replicated as a block (custom sets only latch-tail regs + ISINK/KPLED) | Out of latch scope; listed so the diff is not misread as "custom PMU init = stock". |

`firmware/boot/start.S:97` only reads `RTC_BBPU` bit2 (cold-POR `.noinit` clear) — no latch writes there (V). `dump_main.c:53-82` duplicates `main.c`'s latch (same diffs). `services/ui_power.c:833-836` is the inverse (power-off: `BBPU=(BBPU&0xFF&~0xC)|0x4300` + WRTGR + CBUSY poll) — stock equivalent is the `0x10026440` unlock variant (`0x4308 &~4`); custom masks differ slightly (V).

**Secmain PMU code?** Secmain contains exactly one `0xA0710000` literal hit (`0xF03B0E66`, in data) and one `0xA0730000` hit — no RTC/OSC32CON setter bodies were found in secmain this pass (V: literal scan). The latch code lives in primary (`26098/29C34/264C4/28CC0/281A4/28240`) with EXT twins. ALICE_2 has no `0xA0710000`/`0xA0700000` literals (V).

---

## C. Keypad + GPIO board table

### C.1 GPIO board struct @ `0x10083C14` (V)

Struct words (flash `0x83C14`, VA `0x10083C14`): `+0x00 DIR0=A7C00806`, `+0x04 DIR1=0003EEC0`, `+0x08 PULLSEL0=0001F400`, `+0x0C PULLSEL1=0020113F`, `+0x10 PULLEN0=0001F7E9`, `+0x14 PULLEN1=00E0113F`, `+0x18 DOUT0=04000800`, `+0x1C DOUT1=00000800`, `+0x20 PUPDEN0=BC3E0000`, `+0x24 PUPDEN1=000FE6C0`, `+0x28..0x40 MODE0..6 = 00000000, 11111100, 11111111, 11111111, 11111111, 11011111, 00221111`, `+0x44` pin-byte table (16 B, below), `+0x54..0x5C = FFFFFFFF×3`, `+0x60=041003C0`, sparse zeros after.

Appliers (all V, resolved pools): DIR by `0x100101F4` (LDM struct+0/+4 → `0xA0020000` bank stride `0x10`); DINV zeroed by `0x10010224` (`0xA0020200`, halfword stores — DINV=0 all pins); MODE by `0x1001024C` (7 words → `0xA0020C00`); DOUT by `0x10010280` (`0xA0020300`); PULLEN by `0x100102B0` (`0xA0020100`); PULLSEL by `0x100102E0` (`0xA0020500`); PUPDEN by `0x10010310` (`0xA0020A00`); RESEN zeroed banks0–1 by `0x10010340` and banks2–3 (`+0x20`) by `0x10010368` (`0xA0020B00`). Drive strength is **not** in the struct: LCD init calls `0x10028298(3)` → `GPIO_DRV1[10:8]=3` (`0xA0020810`, V from `0x10028298` disasm). Custom `lcd_setup_gpio()` (`hal/lcd.c:104-145`) reproduces DIR/DINV/DOUT/PULLEN/PULLSEL/PUPDEN/RESEN/MODE/DRV1 values exactly (V: value-by-value match with the struct words above) — no diff.

Mode nibble decoding (note the MODE1 low-end quirk): MODE0 pins0–7 all mode0; MODE1 (`0x11111100`) pins8–9 mode0, pins10–15 mode1; MODE2 pins16–23 mode1; MODE3 pins24–31 mode1; MODE4 pins32–39 mode1; MODE5 (`0x11011111`) pins40–44 mode1, pin45 mode0, pins46–47 mode1; MODE6 (`0x00221111`) pins48–51 mode1, pins52–53 mode2, pins54–55 mode0. Full per-pin mode/pull/dir/dout in `gpio_board_table.csv` (56 rows).

Pull decoding in the CSV uses DZ09 mechanism masks (S): pins whose bit is in `PULLSEL0_MASK(0x43C00BFF)`/`PULLSEL1_MASK(0x00F01800)` take direction from PULLSEL when PULLEN=1 (1=up, 0=down); pins in `PUPD0_MASK(0xBC3FF400)`/`PUPD1_MASK(0x000FE7FF)` take inverted PUPDEN (1=down, 0=up per DZ09 `GPIO_SETPULLDOWN` SET / `SETPULLUP` CLR). Raw bits are also in the CSV so the decode can be re-derived. Highlights (V bits, S decode):

- **GPIO45**: mode0, DIR=1 (output), DOUT=0 (LOW), PUPDEN-mechanism pull-down. Static table leaves the panel reset line low; stock `LCD_Reset 0x10034D70` switches it to mode1 (LSRSTB) via `GPIO_ModeSetup(45,1)` (`0x10040538`) before pulsing `LCD_RSTB`. Custom matches (`lcd_hw_reset`).
- **GPIO47** (panel strap): mode1, DIR=1 in table, PULLEN1 bit15=**0**, PULLSEL1 bit15=0, PUPDEN1 bit15=1 → pull-down via PUPDEN mechanism (V bits; decode S). **Correction to casual readings:** the pull-down does not come from PULLEN1 (bit15 is 0 in `0x00E0113F`); it comes from the PUPDEN1 word. `HARDWARE_NOTES §2` phrasing ("PUPDEN1 bit15=1, PULLSEL1 bit15=0") is consistent with this.
- **KCOL/KROW pins 12–21**: all mode1, DIR=0 (inputs), DOUT=0. KCOL0–4 (pins16,15,14,13,12) pull-up via PUPDEN mechanism (PULLEN=1, PULLSEL=1, PUPDEN=0); KROW0–4 (pins21,20,19,18,17) pull-down via PUPDEN (PUPDEN=1, PULLEN=0/PULLSEL=0). This asymmetry (cols pulled up, rows pulled down) is the classic matrix bias and matches the active-low MEM reads.
- **GPIO1 torch**: mode0 output, DOUT0 bit1=0 in table (off at boot; torch helpers at `0x10038A90/ABC` drive it). **GPIO2**: mode0 output (custom audio-PA reuse; stock has no PA counterpart — S). **GPIO4**: mode0 input, no pull (strap read by PIN-ID helper; SANGLONG select).
- **SIM1 pins37–39 / SIM2 pins40–42**: mode1 (DZ09 SIO/SRST/SCLK names, S). **SD pins31–36**: mode1 — note pin31 is `MCCK` in DZ09 naming but is the MSDC clock on this board (stock `hal/sd.c` comment agrees mode1 for 31–36, V-mode/S-name). **Camera pins25–31** overlap SD pins31 (shared MCCK/MCCM0 naming collision in generic headers; board uses them as MSDC — S). **I²C pins43/44**: mode1 SCL/SDA (V-mode/S-name). **LCD pins46–51**: mode1 LSCE/LSCK/LSDA/LSA0DA/LPTE/RESETB (S-names). **Pins52/53**: mode2 EINT23/24, no stock consumers found in either corpus (prior RE census, S). **Pins54/55**: mode0 AGPIO (S).

Pin-byte table @ `0x10083C58` (V): `81 82 84 8C 8D 8E 8F 90 91 92 93 94 95 9A AB AC` — entries `[0]=GPIO1 torch, [1]=GPIO2, [2]=GPIO4 strap, [3..12]=pins12..21 (0x8C..0x95 &0x7F), [13]=GPIO26 (0x9A) CMPDN, [14/15]=GPIO43/44 (0xAB/0xAC)`. Helpers strip bit7 (`&0x7F`: `40538 ModeSetup / 40574 DirSetup / 404CC DataSetup / 3065C Read`). `0x100282CC` copies entries 12→3 reversed into RAM `0xF00FF874[0..9]` (V: loads `0x10083C64,63,62,61,60,5F,5D,5E,5C,5B` in that order — note the 5D/5E swap in the copy sequence vs straight reversal; bytes are pins 21,20,19,18,17,16,14?,… — treat the RAM buffer order as V-code, the pin identities as V-bytes).

### C.2 Keypad matrix (V mechanism, S mapping)

Stock read path (V):

- `0x100202CC`: `out[0]=MEM2<<16|MEM1`, `out[1]=MEM4<<16|MEM3`, `out[2]=MEM5` (KPD base `0xA00D0000`, MEM1..5 at +4..+0x14, active-low bits).
- `0x1002B52C` (key-is-pressed check): input = scan code; table ptr from `0x10028154` deref+call (RAM-resident table, filled by ROM2 — **not in primary flash**, V); if input == `table[0x4C]` → END path via `0x10025CAC`; else scan `table[0..71]` (count `0x48` at `0x1002B546`) for input; on match at index `i`: refresh MEM via `0x100282CC`+`0x10022F84` (which calls `202CC`), then test bit: `i<32`→word0 bit i, `i<64`→word1 bit i-32, else (`i<96` always true for i≤71) word2 bit i-64; pressed iff bit **clear** (active-low, `tst/beq` at `0x1002B580-584`). MEM5 bits8–15 (would-be indices 72+) are unreachable because the table has only 72 entries (V).
- `0x10025CAC` END sense (V): `return !([0xA0730048] & 1)` — analog-die bit0 inverted (`lsl #0x1F/beq` → returns 1 when bit0=0). END/POWER is **not** a matrix key.
- KPD init `0x1002B84C` (V): for each of 5 pin bytes in RAM buffer, `GPIO_ModeSetup(pin&0x7F, mode=1)` via `0x10039C7C(pin,4,1,0)`; then `0x1002E14C`; `KPD_ENABLE (0xA00D0024)=0`; `0x1002F65C`. Debounce regs (`+0x18/+0x1C/+0x20`) are never written by stock primary (prior RE census retained, S); `KPD_ENABLE` written 0 only here (deinit) — the matrix runs on HW defaults.

**Mapping (stock index → key):** the 72-byte scan-code table is RAM-filled, so its byte values (key codes) cannot be read from flash. What can be stated: stock index `idx` ↔ MEM word/bit as in `keypad_matrix.csv` (`idx=word*16+bit`), MEM1=KROW0(p21), MEM2=KROW1(p20), MEM3=KROW2(p19), MEM4=KROW3(p18), MEM5=KROW4(p17) (V pins via DZ09 `GPIO17_MODE_KROW4 … GPIO21_MODE_KROW0` + board modes; S for MEM↔KROW correspondence, which is the KPD hardware convention also used by custom FW). Key identities per index from the HW-verified custom map (`hal/keypad.c kpd_map`, 20 keys) which matches STOCK_RE agent-3's stock-index-space table exactly at all 20 positions (cross-checked this pass, V-custom/S-stock):

MEM1(KROW0): b1=`6`, b4=`4`, b7=`DOWN`, b10=`5` · MEM2(KROW1): b0=`3`, b3=`1`, b6=`OK`, b9=`2`, b15=`9` · MEM3(KROW2): b2=`7`, b5=`LEFT`, b8=`8`, b14=`RSK` · MEM4(KROW3): b1=`CALL`, b4=`RIGHT`, b7=`LSK`, b13=`#` · MEM5(KROW4): b0=`*`, b3=`UP`, b6=`0`. All other indices 0–71: no key in the HW-verified map (legend U). KCOL pin per MEM bit: **U** — primary evidence does not map MEM bits 1:1 to KCOL pins 12–16 (the KPD hardware encodes scan position in MEM; only 5 columns exist but bits are sparsely used, e.g. MEM1 uses bits 1,4,7,10). `keypad_matrix.csv` therefore lists KCOL as U rather than inventing a bit→pin table. Legend guesses (menu/back/call/OK etc.) are from custom `kpd_key_name` semantics (S).

Custom diff (informational): custom `kpd_poll` polls MEM1–5 directly with the 20-entry map above + END via `[0xA0730048]` bit0 with 20 ms software debounce — functionally equivalent to stock's table-driven check for the 20 populated keys (V). Stock additionally has indices whose legends are unknown (52 of 72) — if any are physical keys not in the custom map, they would appear as `KPD_KEY_UNKNOWN` in custom FW (U, needs HW press test per index).

---

## Method / reproducibility

All VAs above were disassembled this pass with Capstone 5.0.7 (Thumb) from `primary.bin` (VA=file_off+`0x1000A5B0`), `dump.bin` EXT region (VA=file_off+`0x10000000`), and `brom.bin` (`0xFFF00000`), with pc-relative literal resolution annotated in `disasm*.txt`. Scripts: `analyze1.py` (USB/RTC/GPIO/keypad first pass), `analyze2.py` (getters/records/UTF-16 scan), `analyze3.py` (FA8 pool users), `analyze4.py` (pool-resolution sweep over all 3,637 inventoried functions + BROM table), `analyze5.py` (ALICE_2 FA8 user), `analyze6.py`/`analyze7.py` (BROM builder + primary MUSB cluster), `analyzeB.py`/`analyzeB2.py`/`analyzeB3.py`/`analyzeB4.py` (RTC/PMU resolved disasm + caller scan), `analyze8` inline (MUSB helpers), `analyze9` inline (EINT helpers), `gen_deliverables.py` (CSVs + bin). Caller scans covered all Thumb functions in `/tmp/opencode/re_work/primary_inventory/functions.csv` (BL/B/BLX targets); `0x100281A4/28240` have zero primary BL callers (V within that inventory's coverage).

Open items for a follow-up ROM2 pass (not attempted here): (1) secmain/ALICE_2 descriptor builder consuming `0x10066FA8` — EP addresses/sizes, device class triple, `bcdUSB/bcdDevice`, interface order, bmAttributes byte order; (2) RAM scan-code table values at `table[0x4C]` (END code) and indices 0–71 legends for the 52 unmapped positions; (3) MEM-bit→KCOL-pin electrical mapping (needs HW or KPD hardware docs).
