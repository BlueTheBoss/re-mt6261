# Lava A3 (MT6261) — Audio Path Reverse Engineering & Fix Specification

**Date:** 2026-12-13 · **Scope:** everything needed to make the built-in speaker play real PCM
audio and music on the custom firmware, derived from the regenerated stock images.

Evidence base: `dump.bin` sha256 `104b5670…589c7e`, primary carve `primary.bin` (VA `0x1000A5B0`),
ALICE_2 decompressed (`f236ca9051…404fcf`, VA base `0x1024C800`), sec-main decompressed
(`9d303042…a32`, VA base `0xF02684CC`). Full disassembly dump:
`/tmp/opencode/re_work/audio_re/audio_disasm.txt`, reproducer `disasm_audio.py` (same dir).
Confidence: **V** = verified in disassembly this pass, **S** = strong evidence, **U** = still open.

---

## 1. Executive summary — the stock audio chain

```
storage (SD/internal FS)
  └─► ALICE_2 aud_player_media ─► format-open ─► parser/decode component
        └─► MED task / AUDIO Q ─► sec-main pcmRouteService ─► PcmSink
              └─► byte-copy PCM frames ─► DSP DPRAM 0x82200000 (bank:offset from ctx)
                    └─► DSP firmware ─► ABB DAC ─► PMU SPK amp ─► speaker
```

**The single most important fact:** stock ARM code **never programs an audio DAC**.
There are no writes to `AUDIODL` (`0xA0720000`: 0 hits in any corpus — §13.6 V) and almost no
direct AFE register writes outside sec-main's route/clock code. The ARM side's job is:

1. power/clock the AFE + modem TDMA path (primary `0x10033D88`, sec-main clock fns),
2. power the PMU speaker amp (primary field setter, §3),
3. stream decoded PCM samples into DSP DPRAM buffers (sec-main `PcmSink`, §5),
4. let the DSP firmware turn DPRAM samples into analog output.

Our current `hal/audio.c` beeps by toggling the PMU amp enable at tone frequency
(`audio_beep`, square-wave). That path is audible but is **not** the stock path and cannot
carry PCM. The fix is to implement steps 1–3 faithfully and feed PCM frames; decoders
(WAV first) sit in front of the same interface.

### Corrections to earlier assumptions (supersede `docs/STOCK_RE.md` §4.2/§13.6 wording)

- The helpers `0x10044EC4`/`0x10044F0C` are **not the PCM streaming path** — they are the
  island/DSP-RAM loader's byte-swap copy (§4). PCM streaming is sec-main `PcmSink` (§5),
  a plain u16 copy (no byte-swap) to a ctx-defined destination.
- AFE base `0x82CD0000` vs `0x82CE0000` is **both**: `0x82CE0000` is used by the primary
  clock-mode function as a 1-bit gate word (`strh` 0/1 @+0, after TDMA delay); `0x82CD0000`
  is the AFE register block sec-main route code actually programs (+0x00/+0x1C/+0x20).
  HW probe P7 (poke sticks at `0x82CD0000+0x210`) is consistent with the latter.
- `GPIO2` PA-enable in our `audio.c` has **no stock counterpart** (stock amp control is
  PMU-only, §3). Keep it only if HW proves the board needs it (it currently works).

---

## 2. Register map that matters (V)

| Block | Base | Used for |
|---|---|---|
| PMU SPK | `0xA0700D00` | speaker amp: CON0 @+0x00 (EN bit0, VOL bits5:4), CON2 @+0x08, CON3 @+0x0C, CON6 @+0x18, CON7 @+0x1C (bit8 = OBbias/PG) |
| AFE clocks | `0x82C00000` | clock-gate words at +0x10/+0x18 (u16, from AFE mode fn) and +0x20/+0x28 (SET/CLR style, sec-main clock fns write `0x200`) |
| AFE regs | `0x82CD0000` | sec-main route code: +0x00 (u16 store 0), +0x1C (bit5 clear/set semantics), +0x20 (u16 store 0) |
| AFE gate | `0x82CE0000` | primary clock fn: `strh 0/1` @+0x00 selected by mode-table bit9 |
| Modem TDMA | `0x83020000` | free-running counter for delays (`0x1003A410`); `0x83000000` block receives clock words @+0x18/+0x28; `0x83030000+8` = DSP-ready flag (island loader handshake) |
| DSP DPRAM | `0x82200000` / `0x82100000` | PCM buffers (sec-main sink) and DSP tables/code segments (island loader); mailbox/status @`0x82207C40`, `0x82207C5A`, `0x82207DC0`, `0x82207E60` |
| DSP RAM expansions | `0x82040000`, `0x82130000`, `0x82260000` | Island A BE-table expansions (type-4/3/6, §4) |

---

## 3. Primary layer — speaker amp and AFE clocks (V)

### 3.1 Generic PMU field setter `0x10036C14`

Stock PMU register access is table-driven. Setter signature `(base_r0, field_id_r1, value_r2)`:

- record = `field_table + field_id*6`, table base = pool `0x10066690` (primary flash data).
- record layout (verified by extraction): `byte0=id, byte1=reg_offset, u16@2=mask, byte4=shift`.
- operation: `u16[base+reg_off] = (old & ~mask) | ((value<<shift) & mask)`, wrapped in
  `blx 0x1000B068` / `blx 0x1000B060` (SRAM veneers — likely irq-lock/unlock or PMU-domain guards).

Extracted records relevant to audio (base `0xA0700D00`):

| Field | reg_off | mask | shift | Meaning |
|---|---|---|---|---|
| 39 | 0x08 | 0x0001 | 0 | (gain-path bit @CON2; §4.2 "gain field 39" — verify base on HW before use) |
| 58 | 0x00 | 0x0001 | 0 | SPK_CON0 EN |
| 59 | 0x1C | 0x0100 | 8 | SPK_CON7 bit8 (OBbias/PG) |
| 60 | 0x1C | 0x0030 | 4 | SPK_CON7 bits5:4 (volume-related) |

For our firmware the existing direct CON0/CON3/CON6/CON7 writes in `audio_init()` are
HW-proven and equivalent — keep them; use the setter only if we need other PMU fields.

### 3.2 Speaker enable `0x10011898(bool)` (V)

```c
void spk_set(int on) {                       // r0 = on/off
    setter(0xA0700D00, 58, on);              // SPK_CON0.EN
    if (*(u8*)(0xF00A81CA+5) == 1)           // board-config byte in sec-main RAM
        setter(0xA0700D00, 59, on);          // SPK_CON7.bit8
}
```

Stock order is EN-first (the CON3/CON6/CON7 analog domain only accepts writes after EN) —
our `audio_init()` already follows this. There is **no UI→gain mapping in any corpus** (§13.6);
volume policy is ours to define.

### 3.3 AFE clock-mode function `0x10033D88(mode)` (V) — transcribe verbatim

Mode table at sec-main RAM `0xF036BAC0` (in `secmain.bin` at file offset `0x1035F4`),
entries `{u16 w0, u16 w1}`, indexed by `r0`. Pseudocode:

```c
void afe_clock_mode(int mode) {
    u16 w0 = table[mode].w0, w1 = table[mode].w1;
    *(u32*)0x83000028 = w1 & 0x100D;
    *(u16*)0x82C00010 = w1 & 0x0002;
    *(u16*)0x82C00018 = w1 & 0x0220;
    *(u32*)0x83000018 = w0 & 0x100D;
    *(u16*)0x82C00020 = w0 & 0x0002;
    *(u16*)0x82C00028 = w0 & 0x0220;
    if (mode == 3) {
        *(u32*)0x83000098 = w0 & 0x100D;
        *(u16*)0x82C00028 = w0 & 0x0220;    // again
    }
    if (w0 & 0x0200) { tdma_delay(2); *(u16*)0x82CE0000 = 1; }
    else if (w1 & 0x0200) *(u16*)0x82CE0000 = 0;
}
```

`tdma_delay(n)` = `0x1003A410`: spin on the signed delta of the TDMA counter @`0x83020000`
(~2 units ≈ the "delay 2" the stock code uses before flipping the gate).

Mode table (first 12 entries from `secmain.bin`; modes 0–4 are the interesting ones,
5–6 = all-zero = AFE fully off, 7–11 = single-bit probes):

| mode | w0 | w1 | effect summary |
|---|---|---|---|
| 0 | `0x022D` | `0x0002` | `83000028=0`, `82C00018=0x220`, `83000018=0xD`, `82C00028=0x220`, gate→1 (after delay) |
| 1 | `0x0001` | `0x022E` | `83000018=1`, `82C00020=0`, `82C00028=0`, gate→0 |
| 2 | `0x0000` | `0x022F` | `83000018=0`, `82C00010=2`, `82C00018=0x220`, gate→0 |
| 3 | `0x022D` | `0x0000` | like mode 0 + extra `83000098=0xD` write, gate→1 |
| 4 | `0x0001` | `0x022C` | `83000018=1`, gate→0 |
| 5 | `0x0000` | `0x0000` | everything 0 (AFE clocks off) |

Which mode index means "speaker on" must be confirmed against the caller (route service
state machine, §5.3) — candidates are modes 0/3 (gate=1). The table-copy initializer
`0x10033DF0` copies 23 dwords from the sec-main table area (`0xF036BAC0` region, via
`0xF008C31C` src / `0xF008C454` dst pools) — i.e. the table is *built* in RAM at boot;
in our FW we can simply embed the extracted constants above.

### 3.4 Sec-main AFE clock writers (V)

Five sec-main functions reference the `0x82C00020` clock word (pools refs collected by
one-pass LDR-literal map): e.g. `0xF0272ACE` stores `0x200` to `[0x82C00020]`, does
route/clock calls, then stores the computed word to `[0x82C00010]`. Pattern: **set bit9
(0x200) in the CLR/SET clock word, call route helper, then program the low word** —
mirror this ordering instead of our current one-shot `AUDIO_CG_CLR0=0x8342` style writes
(which came from fernly and are unverified on this base; keep only if Phase-0 HW test passes).

---

## 4. Island/DSP-RAM loader `0x1005B8A0` — what the byte-swap helpers really do (V)

Correction of the §13.6 shorthand: `0x10044EC4` (→`0x82200000`) and `0x10044F0C`
(→`0x82100000`) are **generic DSP-RAM copy helpers** used by the Island-A loader at boot:

```c
// dest = BASE + (r0<<16) + (r1<<1); copy r2 bytes from r3, byte-swapping each u16
void dpram_copy_be(u16 bank, u16 off_words, u32 len_bytes, const void* src);
```

Loader dispatch (by selector id in ctx `r5`, via sel1 `0x10030780` / sel2 `0x100307F8`):
most selectors get BE-table expansion into DSP RAM (`0x10044E84` type-4 → `0x82040000+(A<<2)`,
`0x10044F0C` bank3 for type-3 → `0x82100000` bank, type-6 `0x10044EC4` bank6 →
`0x82200000` bank 6). Selector **5** copies a stored chunk directly from flash
`0x10079424` (Island-A region) via `0x10044EC4(r0=6, r1=chunk_off, r2=chunk_len, r3=src)`.

Completion handshake after loading: wait for ctx flag `[ctx+0x14]==expected`, clear
`u16[0x82207E60+0x16]=0`, set `u16[0x83030008]=1`, poll again, store selector byte to
`[0xF009548C]`.

**Implication:** DSP RAM (code segments? coefficient tables) is populated from Island
chunks at boot, outside sec-main. Our FW currently never runs this loader. Whether the
audio DSP firmware itself is loaded this way vs by EXT/BL1 scatter is §7's open question —
but any "DSP does nothing" symptom must first check: are the Island-A DSP segments loaded?

---

## 5. Sec-main PCM sink protocol (V) — the actual streaming interface

### 5.1 Buffer descriptor ctx (RAM `0xF00AC94C`, reached as pool `0xF00AC96C`−0x20)

| Offset | Type | Meaning (from copy/silence fns) |
|---|---|---|
| +0x00 | u16 | DPRAM offset (words): dest += off<<1 |
| +0x0A | u16 | DPRAM bank high part: dest += bank<<16 |
| +0x0C | u16 | sample count for this frame |
| +0x19 | u8 | state/owned flag (silence-fn clears after callback `0xF030310C(0,4)`) |
| +0x0A(b) | u8 @ctx+0xA | sink-enabled gate (checked by copy fn) |

Destination formula (all three sink fns): `dest = 0x82200000 + (bank<<16) + (off<<1)`.

### 5.2 Copy / silence / status functions

```c
// 0xF02CD554  PcmSink copy: if enabled, copy ctx.count u16 samples src->DPRAM (NO byte-swap)
void sink_copy(void* src) {
    if (*(u8*)(ctx+0x0A)) return;
    u16* dst = 0x82200000 + (ctx->bank<<16) + (ctx->off<<1);
    for (i=0;i<ctx->count;i++) *dst++ = *src++;
    if (ctx->state19) { cb(0,4); ctx->state19 = 0; }        // 0xF030310C = completion cb
}
// 0xF02CD5A0  silence fill: same dest/count, writes 0
// 0xF02CD5D4  mailbox status: reads nibbles at 0x82207C40+0x18/0x1A (and 0x82207DC0+0x0A)
//             compares against expected state arg -> bool
// 0xF02CD60C  mailbox poke: RMW u16 @0x82207C5A (mask 0xFEF0 / orr 0x0101 by arg)
```

Note the copy path does **not** byte-swap (samples are already DSP-native order when they
reach the sink — any swapping is the decoder/renderer's job earlier in the chain).

### 5.3 Route state machine (AFE side, V)

The function ending at `0xF02A51FE` (14+ references to pool `0x82CD0000`) is the audio
route switcher. Register-level effects, all conditional on ctx bytes `[r4+0x18]`,
`[r4+0x19]`, `[r5+0x18]`, `[r5+0x19]` and a mode byte at `[0xF008E410+0x40]`:

- helper `0xF0302EBC(0,0)` / `(0,1)` — AFE mode/clock apply (args are route on/off pair);
- `u16[0x82CD0000+0x1C] &= ~0x20` (clear bit5), `u16[0x82CD0000+0x20] = 0`,
  `u16[0x82CD0000+0x00] = 0` — route teardown/mute sequence;
- transition handler `0xF0305D94`, message send `blx 0xF02EB538`.

For our implementation we don't need the full state machine: we need the *stable-state*
register values for "speaker route active" = the state after route-up. Extracting that
exact snapshot is a Phase-0 transcription task (start at `0xF02A5146` callers / the
`0xF0302EBC` body). Until then, do **not** invent AFE writes (F11 lesson).

### 5.4 DPRAM/AFE pool map in sec-main (V, one-pass LDR-literal census)

- `0x82200000` pools: 6 sites — sink cluster `0xF02CD550/59C/5D0`, `0xF02B36B0`, `0xF02BC9D8`, `0xF035D7B0`.
- `0x82100000` pools: 2 sites — `0xF028D160`, `0xF035D7B4`.
- `0x82CD0000` pools: 18 sites — route fn `0xF02A520C` (4 refs), `0xF03066AC` (6 refs,
  likely the main AFE init), plus `0xF028CA5C/CB24`, `0xF02A56FC`, `0xF02BF9F8/FAF0`,
  `0xF02CBCB8`, `0xF0307414`, `0xF0309D5C/EC0`, `0xF030E414`, `0xF0310E6C/F78`, `0xF035EE3C/64/F71C/784`.
- Clock word `0x82C00020` pools: 5 sites (§3.4).

`sp_drv.c` string VA `0xF034CF0C`, `PcmSink.c` `0xF03038F4`, `pcmRouteService.c`
`0xF02C33C0`/`0xF03018FC` (assert strings have no absolute-pointer xrefs — MTK assert
tables reference them relatively; function identification above is by pool census, which
is stronger evidence anyway).

---

## 6. ALICE_2 player layer (V)

Chain (from §13.6, re-verified this pass at the noted VAs; ALICE_2 VA = `0x1024C800`+dec_off):

- `aud_player_media` object: alloc `0x84`, type 8, vtbl dec `0xC8D10`; component @`ctx+0x28`,
  format byte @`ctx+0x6E` (signed).
- **Dispatcher** dec `0x43178` (VA `0x1028F978`, verified): commands **6, 7, 8, 0x14, 0x15, 0x16**
  dispatch through component vtbl slots `+0x78` (cmd16 lazy-init alloc `0x4000` type-6),
  `+0xC0/+0xC4` (cmds 6/7 getters), `+0xD8`; unknown cmds return via `0x1028FA64` default.
- **Format-open** dec `0x5653C` (verified): fmt byte `[ctx+0x6E]`: `30`→AAC handler,
  `7/8`→DAF handler, `13/16`→DAF handler, `2`→(r2=fmt passthrough), else error `0xD3`;
  handlers called as `blx r4` with `r0=ctx+0x2C`.
- **Parsers (constants verified in docs, §13.6):** DAF sample-rate whitelist
  8/11.025/12/16/22.05/24/32/44.1/48 kHz iff ch∈{1,2}; AAC ADTS sync `(b&0xF6)==0xF0`,
  frame len `((b3&3)<<11)|(b4<<3)|(b5>>5)`; AMR frame walk `FT=byte>>3`, `len=(tbl[FT]+7)>>3`,
  `#!AMR` check; **WAV ops table @dec `0x80F68`** (verified in binary: `'RIFF','WAVE','fmt '`
  then 7 fn pointers @`0x102DD5xx–0x102DD9xx`; ch@+0x76, bits@+0x74).
- **MIDI/iMelody:** DCMG-E chunk 66 (decoded, §4.3 of RESEARCH.md) contains a full SMF MIDI
  parser (RIFF skip 20 → `MThd`, fmt≤2, tracks 1–64) + iMelody parser; dispatch 0=MIDI, 3/1=iMelody.
- Extension registry has **no audio extensions** — playable list is parser-proven;
  `.ogg` is suffix-check only, `.m3d` registry-only.
- Recording exists (`aud_record_mutex`, AMR, buffers `0x3000/0x4000`) — out of scope.
- **A2DP/SCO:** SBC caps are peer/DSP-side (no static caps in corpora); **no AP-side
  DAI/AFE writes exist in any BT/SCO path** (§13.4) — BT audio rides the same DSP route.

---

## 7. The DSP question — what remains unknown (U, with evidence)

Stock music audibly works, so *somewhere* a DSP runs audio firmware. Evidence for/against
the loader pieces:

- **For Island-A loading DSP-side material:** the loader (§4) expands BE tables into DSP RAM
  banks `0x82040000/0x82130000/0x82260000` and byte-swap-copies a stored chunk to bank 6 —
  these are DSP coefficient/table segments, loaded by ARM at boot.
- **No large DSP-code copy found** in primary/BROM/EXT disassembly targeting DPRAM banks
  (census of `0x82200000` pools in primary: only the two helpers + bank table + 2 other refs
  @`0x10028ADB`, `0x1003410C` — the latter two are inside functions worth a look, see §9).
- GSM L1 DSP patch is **absent from `dump.bin`** (§12.1: "no DSP binary in any plaintext
  corpus") — but GSM L1 and *music* DSP may be different loads. The unexplained Island-B
  residual blob (§4.4 RESEARCH.md, 34,611 B @flash `0xB1B20`) is a *candidate* DSP patch
  segment; its size is in the range of one bank segment.

**Deciding experiment (Phase 0, HW):** with stock-exact AFE clocks (§3.3, candidate mode 0)
+ SPK on (existing `audio_init`) + repeated helper-identical writes of a known sine pattern
to the sink destination (bank/off/count from a fabricated ctx per §5.1), listen:
audible ⇒ DSP + route already alive under our boot (loaded by BL1/EXT scatter or resident);
silent ⇒ DSP load path (§4 loader + possibly residual blob) must be replicated first.

**Update 2026-12-22 (after running the experiment):**

- The DSP ROM boots and acks our handshake (`0x5555` then two `0x8888`), and the
  in-tree boot now loads the same always-expanded island segments stock does
  (selectors `0xFF`/`0x18`, see §4) - the sine is still silent and the PCM
  mailbox (`0x82207E6C..`) is never written, so the DSP firmware does not
  reach its PCM service.
- The indirect selector tables were decoded offline by emulating the stock
  descriptor reader + codec under Unicorn (`0x100465CC` → `0x10045428` →
  `0x10047720`, stubbing the runtime vtable thunks `0x1003A104`/`0x1003A110`).
  Every selector decodes to exactly its declared length with the decoder's own
  success status: selector 5 → 15855 B, 7 → 20364 B, `0x19` → 438 B, general →
  24990 B. The codec is MTK-proprietary (not zlib/bz2/LZMA).
- Selector 5's complete load set (bank 4 main @`0xC00` words, bank 6 Island-A
  chunk @`0x1400`, bank 3 table @`0x200`) is now written by the firmware
  handshake - the mailbox still stays zero.
- **Mailbox semantics identified** (MT6261 SDK `inc_dpram.h`, SHERIF
  shared-memory map, 2026-12-23): the AP-visible words are the PCM ring
  descriptor - DSP word `0x3F36/37/38` = `PCM_Rount_Data_Address/Length/
  Pagenum` (= `0x82207E6C/6E/70`), `0x3F06` = `DSP_PCM_CTRL` with states
  `IDLE/INIT/READY/START(4)/RUNING(8)/STOP(0x10)/ABORT(0x40)`,
  `0x3F07/08` = `DSP_PCM_W/R` pointers (`0x82207E0E/0x7E10`). Writing
  every state to `0x82207E0C` leaves it unchanged and the R pointer at
  0 - the DSP firmware never polls the PCM control word, so the loaded
  firmware is not running the PCM task.
- Conclusion: the missing piece is the AP-side `PcmSink` start protocol
  (§5): ring geometry in ctx `0xF00AC94C` (+0 offset, +0xA bank, +0xC count),
  command bits poked at `0x82207C58/5A`, DSP status nibbles read back from the
  same words and `0x82207DCA`. Porting that sequence (with its mailbox setup)
  is the next step, not more firmware-segment loading.

**Update 2026-12-23 (DSP core identified + mailbox protocol located):**

- The DSP core is **ADSP-21xx-compatible** (Analog Devices ADSP-2100 family):
  24-bit instructions, 14-bit address spaces (matching the 16K-word DPRAM).
  Verified against the public ADSP-2100 opcode tables and MAME's adsp2100
  core: Type-3 DM ops (`addr = bits[17:4]`, register group `bits[19:18]`,
  direction bit 20) cluster in real memory regions, and jump/call candidates
  (top byte 0x18-0x1F) hit in-range targets with repeated destinations and
  varying condition codes. Disassembler: `tools/adsp_dasm.py`.
- The real AP<->DSP mailbox is the shared command/status nibble set at
  `0x82207C58/5A` (+`0x4A`, `0xDCA`); `0x82207E0C` (PCM_CTRL) is DSP-internal
  and only ever touched by the AP through computed addressing
  (`0x82207E00 + 0xC`). AP writes INIT(1) -> the DSP must report RUNNING(8);
  service on READY(2) consumes the W/R pointers and sets START(4); stop is
  IDLE(0)/ABORT(0x40).
- Our driver now implements that handshake (`audstart`/`audstop`) and the
  SDK's FLEXI ctrl write (`0x82207CC8 |= 5`). HW: the DSP still never leaves
  INIT, with any stock module loaded (5/7/25/0x1771/0x18/0xFF), any ring
  geometry and any mailbox command. The SDK's own `PcmSink.c` confirms the
  `Initialized` gate bit is DSP-authored, i.e. the DSP audio task itself
  never runs.
- DSP module identities (SDK `dsp_ram.lib`): 0xFF = Header_Kernal @0x400,
  0x18 = Audio_Header @0x460, sel7 = TCH @0x460, 30 = VSG @0x3F00;
  DDID map in `SDK_SOURCES.md`.
- TDMA was started on HW (`0x83000018=1`, GSM frame geometry) as a
  scheduler-clock hypothesis - the DSP PCM task still does not start.

---

## 8. Implementation specification — how to completely fix audio

### Phase 0 — Transcription & experiment (no new FW behavior)

1. Transcribe `0xF0302EBC` (AFE apply) + the route-up stable state (§5.3); transcribe one
   `0x82C00020` clock writer (§3.4) verbatim.
2. HW experiment per §7 (sine → DPRAM sink dest, GPT4-paced frames). Record: audible?
   pitch vs programmed rate (validates TDMA/AFE clock), mailbox nibble fields at
   `0x82207C40` before/after (validates §5.2 status reads).
3. Check the two unexplained primary `0x82200000` refs (`0x10028ADB`, `0x1003410C`)
   and the Island-B residual header against DSP bank sizes.

### Phase 1 — `audio_pcm` downlink (the core fix)

New `firmware/hal/audio_pcm.{c,h}` (keep `audio.c` amp logic; add):

```c
typedef struct { u16 bank, off_words, count; } sink_ctx_t;   // §5.1 layout
int  audio_pcm_init(void);        // afe_clock_mode(candidate) + spk on (existing seq)
int  audio_pcm_write(const s16* samples, u32 count); // copy to 0x82200000+(bank<<16)+(off<<1), u16 native order
void audio_pcm_silence(u32 count);// §5.2 zero-fill
bool audio_pcm_dsp_ready(void);   // §5.2 mailbox nibble compare
```

- Feed pacing: FreeRTOS task clocked by GPT4 tick; frame size = `ctx.count` from the
  transcribed sink (confirm in Phase 0; expect 160/320-sample frames at 8/16 kHz class rates).
- Underrun: write silence (never leave stale samples looping).
- Simulator: extend `simulator/stubs.c` with a DPRAM window that records sink writes;
  assert dest formula + count + no byte-swap in host tests.
- Keep amp-toggle `audio_beep()` as fallback until HW-proven, then reimplement keytones
  as PCM sine bursts through the new path (stock itself has no DAC beep — §13.6).

### Phase 2 — Sources, in order

1. **WAV** (`services/audio_wav`): RIFF/fmt/data walk per ops table; formats: PCM 8/16-bit,
   8–48 kHz, mono (downmix stereo); linear resample to sink rate; stream from SD via
   existing PIO path with double-buffering. Test vectors: stock tone (secmain dest-rel
   `0x129E30`, 22.05 kHz 8-bit mono) + generated fixtures, host-verified.
2. **MIDI/iMelody**: port SMF parser from DCMG-E chunk 66 logic; synth = sine/square
   wavetable voices → PCM. Offline-render tests first, then realtime.
3. **AMR**: frame-walk per §6 constants; decoder port (fixed-point NB). Host vector tests;
   ARM7 perf check on HW. **AAC/DAF/MP3**: open-source decoder ports behind the same
   `audio_pcm_write` interface — do last, evaluate RAM/CPU on device.

### Phase 3 — Integration

- UI: player scene (file list from SD `\Audio\`, play/pause/status) reusing `ui_shell`
  patterns; volume via existing `audio_set_volume` (consider field 60/CON7 semantics, §3.1).
- Routing: speaker default; earpiece/headset route only after route-up state is transcribed
  (§5.3) — do not guess AFE writes.
- Recording, BT A2DP, FM audio-out: out of scope until Phase 1–2 are HW-proven.

### Risks

- DSP-not-loaded (Phase 0 gate) — mitigated by §7 experiment before any decoder work.
- False-positive sink dest if ctx semantics differ (bank/off derivation is V, but which
  bank:off the *route* selects for speaker is Phase-0 HW confirmation).
- Sample-clock mismatch → pitch error (detectable in Phase 0 by sine pitch).
- Decoder CPU cost on ARM7 (AAC/MP3) — measure on HW before committing UI.

---

## 9. Function/address index (audio-relevant, V unless noted)

| VA | Role |
|---|---|
| `0x10036C14` | PMU field setter (table `0x10066690`, 6-byte records) |
| `0x10011898` | SPK enable (fields 58/59, board byte @`0xF00A81CA+5`) |
| `0x10033D88` | AFE clock-mode apply (table @`0xF036BAC0`, §3.3) |
| `0x1003A410` | TDMA delay (counter @`0x83020000`) |
| `0x10044EC4` / `0x10044F0C` | DSP-RAM byte-swap copy → `0x82200000` / `0x82100000` (island loader) |
| `0x1005B8A0` | Island/DSP loader dispatcher (sel1/sel2, case-5 bank-6 copy, handshake) |
| ALICE_2 dec `0x43178` | `aud_player_media` dispatcher (cmds 6/7/8/0x14/0x15/0x16) |
| ALICE_2 dec `0x5653C` | audio format-open (fmt byte @ctx+0x6E) |
| ALICE_2 dec `0x80F68` | WAV ops table (`RIFF/WAVE/fmt ` + 7 fn ptrs) |
| sec-main `0xF02CD554` | PcmSink copy (ctx @`0xF00AC94C`) |
| sec-main `0xF02CD5A0` | PcmSink silence-fill |
| sec-main `0xF02CD5D4` | DSP mailbox status (`0x82207C40`/`0x82207DC0`) |
| sec-main `0xF02CD60C` | DSP mailbox poke (`0x82207C5A`) |
| sec-main `…0xF02A51FE` fn | AFE route state machine (`0x82CD0000` +0/+0x1C/+0x20) |
| sec-main `0xF0272ACE` (+4 siblings) | AFE clock-word writers (`0x82C00020`/`0x82C00010`) |
| sec-main strings | `sp_drv.c` `0xF034CF0C`, `PcmSink.c` `0xF03038F4`, `pcmRouteService.c` `0xF02C33C0`, `apm_comp.c`, `MedAdapt.c` |

Unexplored leads: primary `0x82200000` refs @`0x10028ADB`, `0x1003410C`; sec-main
`0xF035D7B0/B4` (paired 822/821 pools — second sink?); `0xF03066AC` cluster (6 refs —
likely main AFE init, transcribe in Phase 0).

## 10. Reproduction

```sh
python3 /tmp/opencode/re_work/audio_re/disasm_audio.py > /tmp/opencode/re_work/audio_re/audio_disasm.txt
# inputs: primary.bin (primary_inventory/), secmain.bin (secmain_regen/), alice2_decomp_translated.bin
```

Cross-refs: `RESEARCH.md` §4/§6/§8, `docs/STOCK_RE.md` §3/§4.2/§6/§13.1/§13.6,
`docs/HARDWARE_NOTES.md` §audio, BT/GSM DSP-load context in RESEARCH.md §8–9.

## 11. Current implementation update (2026-12-23)

The earlier Phase 0/1 task list above is historical and is partially implemented:

- `firmware/hal/dsp_audio_init_data.h` now contains the recovered stock DM init
  blocks (82, 40, and 32 words) and `audio_pcm.c` copies them to the observed
  DM addresses, after writing the stock audio-table preamble at `0x82207CAA` and
  `0x82207CAE`.
- `audio_pcm_init()` now calls `audio_pcm_dsp_start()` after the playback route
  and ring parameters are configured. `audsine` and the Music UI expose start
  failure separately from geometry failure.
- Hardware still reports DSP state INIT (`0x82207B14=0x8000`), no ring geometry,
  and no sound. The missing AP-side start call and static DM init hypothesis are
  closed; DSP task execution/dispatch remains the blocker. See `docs/HW_PROBES.md`
  for the selector, TDMA, and DM init experiments.

The next useful work is to identify what starts or schedules the DSP PCM task in
the stock boot/runtime sequence. Do not repeat selector sweeps or treat the
AP-side PCM start request as missing.
