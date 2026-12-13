# Lava A3 Stock Firmware — Reverse-Engineering Map (`dump.bin`)

> **Scope:** everything in the stock 4 MB SPI-NOR dump **except the GSM/RF
> protocol stack**, which is mapped only at its boundary (where it lives,
> what it interfaces to) so it can be revisited later. Goal: an
> implementation-ready map for porting every sensor and peripheral to the
> custom firmware in `firmware/`.
>
> **Primary sources:** `dump.bin` (SHA-256
> `104b56708d6a5706304b5d0ec796b6853650c877a052a9568287847d1e589c7e`, 0x400000 B)
> at flash offset 0 ⇒ XIP VA `0x10000000 + offset`; `brom.bin`
> (SHA-256 `7409a962a9e331aa8b5bd4e1d87a2d88cc0f2d0195c7a72f1165d4d1936b8d61`,
> 64 KB at `0xFFF00000`); `dump_20261207_213810.bin` (SHA-256
> `90b595b1db43c1fcb3efcac7af055a20d3f502d68e5e62001d98ab54c04234b3`) is a
> **post-flash dump with our custom firmware in the `0xA000` slot**
> (differs from stock in `0xA020` GFH len + `0xA5B0–0x1AA0F`, truncated at
> `0x1B6000`) — **not** stock, not used as a source except as flash proof.
> Method: `arm-none-eabi-objdump` + Capstone Thumb/ARM disassembly, Python
> literal-pool/MMIO cross-reference scans, strings/entropy/magic scans.
> Cross-checks: `refs/fernly`, `/tmp/opencode/DZ09`, existing
> `docs/HARDWARE_NOTES.md` / `docs/HARDWARE_NOTES.md` §10 — every claim below was
> re-verified against the bytes; confidence is marked **V** (verified in
> disasm), **S** (strong string/literal evidence), **I** (inferred), **U** (unknown).
> `refs/GFP-105A-jailbreak` (same MT6261 SoC, different board) was consulted
> and mostly **rejected**: its `pack_gfh.py`/`firm-switch` GFH offsets
> (`MMM\0`, load@+8…) do not match this dump's headers — do not reuse.
>
> This file supersedes scattered notes for *stock behaviour*; register
> facts already proven on hardware stay in `HARDWARE_NOTES.md`.

---

## 1. Device identity (V)

| Item | Value | Evidence |
|---|---|---|
| SoC | MediaTek MT6261 (ARM7EJ-S, Thumb, ~260 MHz stock MPLL) | ROMINFO |
| Board / project | `ZB1803_INDIA_PCB01_GSM_MT6261_S00` | `MTK_ROMINFO_v09` @ flash `0xA8C0` (VA `0x1000A8C0`) |
| Stock binary | `LAVA_A3_032_024_V3.0_M017_20191107_ENG_IN.BIN` | ROMINFO @ `0xA950` |
| Build string | `LAVA61M_2432_11C_HW`, `2019/11/07 15:07`, `BUILD_NO`=`11CW1352MP ZB1803_INDIA` | @ `0xBC910`–`0xBC957` and DCMGBODY @ `0x16CC20` |
| Flash chip | Winbond 4 MB SPI NOR (`0xef7016` per existing notes) | — |
| Panels fitted (both drivers compiled in) | ST7735S **and** GC9106, selected by strap/ID `0x89F0` | §5 |
| SIM | Dual SIM (SIM1 on GPIO37–39, SIM2 on GPIO40–42) | pinmux §4 (GSM excluded beyond this) |

## 2. Flash layout & boot chain (V unless noted)

GFH header format (verified at `0x800`, `0x2800`, `0xA000`, `0xC33DC`;
DZ09 `mtktypes.h` struct, byte-checked): `MMM\x01` + `size=0x38`/`type`
+ `FILE_INFO` + u32 `file_ver=1` @+0x14, u16 `file_type` @+0x18,
u8 `flash_dev=7` @+0x1A, **u8 `sig_type` @+0x1B** (0=none, 1=SHA-1),
u32 `load_addr` @+0x1C, u32 `file_len` @+0x20, u32 `max_size=0xFFFFFFFF`
@+0x24, u32 `offset` @+0x28, u32 `sig_len` @+0x2C, u32 `jump_offset`
@+0x30, u32 `attr` @+0x34. Entry = `load+jump_offset`.
**Correction to our own tooling:** `firmware/boot/mk_gfh.py` and
`HARDWARE_NOTES.md` §10 historically read sig at `+0x17` and jump at `+0x28` —
wrong fields (top byte of `file_ver`, and `offset` resp.); they coincide
numerically in stock BL1/EXT/MAUI so flashing worked by luck. (`mk_gfh.py`
checks fixed to `+0x1B/+0x28/+0x30` in this RE pass — output image
byte-identical, validation only.) Any GFH
writer must use `+0x1B/+0x30` and set **both** `offset` and `jump_offset`.
Signed images carry a trailer: `MTK_FEND` (`0x454E4400`) + SHA-1[20] +
12×`0x00` pad — **verified**: BL1 hash `b296c572…` @`0x2698`, EXT hash
`2bbd8420…` @`0x9CE8` both match recomputation. EXT validator
(`0x1000339C`/`0x10003412`) checks bounds/`file_type` and **skips SHA-1
when `sig_type==0`** — the unsigned-MAUI slot is code-verified, not assumed.
Boot header at `0x0`: `SF_HEADER_v1` (`SF_BOOT`, `rw_unit=0x200`), then at
`0x200` `BR_Layout_v1` (`BRLYT`, boot_region `0x800`, main_region `0x9D08`)
with two 20-byte `BBBB` descriptors (BL1 type1 `0x800–0x26B8`, EXT type2
`0x2800–0x9D08`). MAUI GFH chain (@`0xA000`, 7 sub-headers to `0xA5B0`):
FILE_INFO, MAUI_INFO (build strings, `0x2FE000` word), FLASH_INFO
(**FTL start `0x2B5000`, size `0x49000`**), CBR_INFO (zero), MBA_INFO
(`0x06000000/0x07000000`), CMEM_ID_INFO (NOR JEDEC IDs incl. `EF 70 16`
Winbond 4 MB), CMEM_NOR_INFO (size `0x400000`, unit `0x1000`).

| Flash off | VA (XIP) | Size | Contents |
|---|---|---|---|
| `0x000000` | `0x10000000` | `0x800` | `SF_BOOT` header (keep untouched) |
| `0x000800` | `0x10000800` | `0x1EB8` file_len | BL1 GFH `sig=1`, load `0x70006000` (SRAM), type word `0x01070001` |
| `0x002800` | `0x10002800` | `0x7508` | EXT_BOOTLOADER GFH `sig=1`, load/jump `0x10002800`, `0x01070002` |
| `0x00A000` | `0x1000A000` | `0xB8FDC` | Primary MAUI GFH `sig_type=0` (**unsigned** — our patch point), load `0x1000A000`, jump `+0x5B0` ⇒ entry `0x1000A5B0` |
| `0x00A5B0` | `0x1000A5B0` | ~`0xB8E2C` to secondary | **Primary MAUI ROM** (plaintext Thumb code+data, see §3) |
| `0x0C33DC` | `0x100C33DC` | `0x1F13B0` | Secondary GFH, type word `0x00070108`; ALICE-compressed body (§8) with embedded `DCMGBODY` @ `0x16CC20` and `ALICE_2` @ `0x17F5E0` |
| `0x2B4800` | `0x102B4800` | ~`0x800` | `LAVAMOD2` vendor stub/code in Thumb (jump stubs at `+0x08`, `0xE0xx` pool) |
| `0x2B5000` | `0x102B5000` | to `0x300000` | FTL mapping area + FAT12 FS (boot sector @ `0x2C3A00`) + NVRAM records (§7) — **never overwrite** |
| `0x300000` | `0x10300000` | `0x100000` | Erased tail (`0xFF`, entropy 0) |

Entropy map (4 KB blocks): plaintext code `0x0–0xC33DC` ≈ 6.5–7.0;
`0x0D0000–0x2B4700` ≈ 7.97–8.00 (ALICE-compressed, §8); `0x2B5000–0x300000`
≈ 2–4.5 (FTL/FAT/NVRAM, mostly `0xFF`/`0x00`); `0x300000+` = `0xFF`.

Boot chain (V): BROM reset (`0xFFF0003C`, `sp=0x70003F58`) → SF/BRLYT parse
(`SF_BOOT`/`BRLYT` compares in BROM) → SHA-1-verify + copy BL1 to SRAM
`0x70006000` → `"Jump to BL"` → BL1 (`0x70006140`, stack `0x7000A5FC`,
scatter-load) → EXT_BOOTLOADER XIP (`0x10002860`, Thumb main `0x100028BC`,
cache-menu, SRAM veneers at `0x70005xxx`) → validates primary GFH
(`0x1000339C`, **no hash check for sig=0**) → `"Bye bye bootloader,
jump to=%x"` @`0x10008B58`, **conditionally `STRH 3,[0xA0510000]`**
@`0x10008B3E` (flag source unknown; an unconditional setter also exists
@`0x10008B00`) → `bx r0` @`0x100099FC` → MAUI entry `0x1000A5B0`
(8× `LDR PC,[PC,#24]` vectors to literals
`0x1000A670, 0x22C, 0x24C, 0x288, 0x2A8, 0, 0x700087A0, 0x12E4` — low
bank-0 RAM offsets + one SRAM handler, valid only in mode 3).
MAUI reset @`0x1000A670`: copies **64 B** (8 vectors + 8 literals) to
`0x0`, saves `lr/sp` @`0x70008300`, then stages a **128 B** table at
`0x003FB000` **from SRAM `0x70004040`** (via `0x1000B478`; writer of the
SRAM staging unknown), per-mode SRAM stacks (`0x70009474` IRQ,
`0x70009C74` SVC/ABT…), final `bx 0x1000B415` (Thumb). WDT disable
earliest verified at BROM `0xFFF052C0`→`0xFFF05730` `(mode|0x2200)&~1`.

**Custom-FW safety:** writable slot `0x00A000–0x2B5000`; never touch
`0x000000–0x00A000` (signed boot) or `0x2B5000–0x300000` (IMEI/calibration).

## 3. Primary MAUI image structure (`0x1000A5B0–0x100C33DC`)

Plaintext, Thumb code with ARM islands (reset/`alice.c` helpers at
`0x1000A670+`, exception helpers near `0x100A6xx`, ARM handler code before
the weak-vector block at `0x100C2F00`). Embedded assert/source strings give
the module inventory (V, file offsets = VA−`0x10000000`):

- Boot: `bl_Main.c`, `bl_FTL.c`, `flash_disk.c`, `flash_mtd.c`,
  `flash_mtd_sf_dal.c`, `combo_flash_nor.c`, `SSS_secure_shared_v5.c`,
  `bl_Secure_v5.c`, secure-boot token checks (`SIG_SINGLE`, `CBR_RECORD_SECURE_RO_*`).
- DCL drivers: `dcl_pmu6261.c`, `dcl_pmu_common.c`, `dcl_rtc.c`, `rtc.c`,
  `dcl_gpio.c`, `gpio.c`, `cache.c`, `emi.c`, `bmt_hw.c` (battery/charger),
  `dcl_f32k_clk.c`.
- Graphics/OS: `g2d_common_api.c` (G2D HW accel), `gdi.c`, `gdi_util.c`,
  `gdi_layer.c`, `gdi_image.c`, `gdi_image_hwjpg_v2.c` (HW JPEG), `idma.c`,
  `ddload.c`, `alice.c` (decompressor, §8), `audio_service.c`,
  `MD_TOPSM.c`, `patch/sys_patch_bin_t.c` @ `0x83422`.
- Panic/debug: `[%d] Assert fail: Caller Address: 0x%x Line: %d … Product:
  %s Version: %s BuildTime: %s` @ `0x64238`; SWLA/SWTR tracing, TST ring
  buffer, memory-dump exception handler. Vectors-to-`fault` behaviour in
  our FW mirrors stock "assert fail" → exception dump → WDT reset.
- **Embedded data blobs (V):** primary "islands" are **stock LZMA1**
  chunks (header13: props `0x5C`=lc2/lp0/pb2, dict 4 MiB, unpacked u64;
  the recurring `0x4000005C` word). **Island B** `0x084BC0–0x0BA253`
  decodes as **60 LZMA chunks** @`0x84BC4–0xB0F08` (agent-6, byte-exact):
  1–43 GIF/icons/fonts (real `GIF89a` in chunks 1/9/41/42), 44–51
  unicode/glyph tables (3958 B ea), 52–60 UTF-16LE **language packs**
  (EN technical 732 strs, EN menu 983 strs, Hindi, Tamil, Telugu,
  Kannada, Gujarati, Punjabi, EN misc + 15 language names whose packs
  live in sec-main). Outputs in `/tmp/opencode/re_work/alice_out/`.
  **Island A** `0x067074–0x07C507` (~87 KB): **15 trailer-described
  chunks** (13 raw LZMA1 streams with *synthesized* headers — wrapper
  `0x10045428`, header pool @`0x45478`; 2 stored raw C02/C03), each
  followed by a 24 B trailer `{A,0,unpacked,self,start,packed_len}`.
  After decode: BE integer tables expanded to PSRAM (type-4 BE-u24→
  LE-u32 @`0x82040000+(A<<2)`; type-3/6 BE-u16→LE-u16
  @`0x82130000/0x82260000+(A<<1)`), paired by selector ID
  (sel1 `0x10030780` / sel2 `0x100307F8` → helper `0x100465CC`) —
  font outline/index tables (exact glyph semantics L, consumer in
  ROM2). Ends `0x7C508` (plain pointer table), not `0x7C488`.
Plain code/config between islands
  (`0x7C488–0x84BBF`, GPIO struct, `patch/sys_patch_bin_t.c`).
  Loader: chunk-table dispatcher `0x1000F0A4`, 20 B entries, types 0–3;
  LZMA core `0x10046FE0` init / `0x10047084` loop / `0x1006145C` ARM +
  `0x100472CC` Thumb range decoder (textbook LZMA, prob init 1024).
  A single `WAVE` header @`0xBD768` is a **dead 44 B template**
  (zero xrefs in primary/EXT/ALICE_2 — agent-E §2; not playable data).
### 3.1 MAUI module/task name tables (V)

Three parallel name arrays at flash `0xBA963–0xBAE77` (index = module ID):
task names (`MBBMSDRV2, L1_2, SIM_2, IRDA, USB, GDC, V2DEC, VCODEC, LLC,
NMC, SOC, SUPC, VSRC, FTC, DRVKBD, GDD, MED, DHCPD, IVD, BEE, IDLE, VFILE,
OPERA_CORE, SAF, ESG, SYSDEBUG, GDI, MMI, EC_TASK, MTKTSK, CAL, EMAIL,
SYNCML, MNL, JAM, NVRAM, ABM, RATCM, RATDM, XDM, EXT_MODEM, SIM, IRCOMM,
REASM, JVM, CERTMAN, JDAEMON, VIDEO, WAP, SNDCP, DHCP, TCPIP, SIP, KMP,
PPP, RTSP, MTP`), then the same with ` Q` suffix (message queues), then
HISR names (`VISUHISR, DRVHISR, GFXHISR, L1_HISR, TIMER_HISR, L1Audio_HISR`),
then more (`IDLR, FMR, PLS, TLS, MMS, NMS, SMS, SNS, GPS, IMPS, UPS, WPS,
CISS, GADGET, TFT, DRVBMT, FMT, DRMT, WMT, BRT, VRT, EMLST, TST, VT, MED-V,
CARDAV, WNDRV, MBBMSDRV, L1AUDIO_SPH_SRV, MATV, MTV, CAL_LOW, UDX, OBEX,
AUX, TFile`) and file-extension table `.ab2 .3g2 .mp4 .ra …`.

**Caveat (V):** presence in these enum tables proves the module ID exists
in the MAUI build config, **not** that a task is created on this board
(e.g. `BT`, `GPS`, `IRDA`, `CMMB`, `JVM`, `WAP` are generic-MAUI modules;
whether each is instantiated depends on the create-task table — §3.2).
**Task-config table (GSM-2, V):** flash `0x10064430` (header
`0x10064418`: count `0x6C`=108) holds 108 records × 24 B
`{name_ptr, queue_ptr, queue_depth, stack_size, entry_ptr, flags}`.
Entry `0xF0F0F0F0` = **not created** (67 records); **41 created**:
`NVRAM, TST, TR, IDLR, RATCM, RSVA, MM, CC, CISS, SMS, SIM, SIM_2, L4,
RR, CAL, CAL_LOW, L1, L1_2, FMR, DRVKBD, DRVBMT, AUX, USB, BRT, AUDIO,
L1AUDIO_SPH_SRV, VFILE, V2DEC, VSRC, FT, FTC, FMT, GDI, MMI, GDC, GDD,
UDX, MED, VIDEO, IDLE, BT`. GSM entries: `L1/L1_2/RR` direct sec-main
(`0xF0269xxx`), `MM/CC/CISS/SMS/SIM/SIM_2/L4/RATCM` via ALICE_2 stubs
→ sec-main handlers (`0xF036xxxx`). Full verbatim table: GSM-2 App.A.

Our FreeRTOS design only needs: MMI (UI), DRVKBD (keys), DRVBMT
(battery), GDI/GDC (graphics), AUDIO/L1AUDIO_SPH_SRV, USB, NVRAM, FS,
SYSDEBUG/TST — the rest is GSM/WAP/etc. and out of scope for now.

### 3.2 OS services to mirror (V)

MAUI is **Nucleus PLUS** (`Copyright (c) 1993-2000 ATI - Nucleus PLUS -
Version ARM 7/9 1.11.19` @`0x66599`) with KAL-style layering: tasks +
per-module message queues (`<NAME> Q`), HISRs (`VISUHISR, DRVHISR,
GFXHISR, L1_HISR, TIMER_HISR, L1Audio_HISR`), event scheduler
(`Evshed Pool`, `stack_resources_init`, `Warning: Next event has delay
less than current time.` @`0x361C4`), pools (`SYSPOOL, INTSRAM, INTVECT`,
`Buff%d`), mutexes (`sys_mem_mutex`, `intram_mem_mutex`, `hisr_stack_mutex`
in ALICE_2; `MTFMLock`, `SD_DRV_LOCK`, `SFI_DEV_LOCK`, `FSComLock`,
`IMGDEC HW MUTEX` in primary). Task stacks/queues are created from a
config table at init (`stack_init_tasks()` / `stack_init_task_config_info`
strings in ALICE_2) — so the *created* task set is defined in the
decompressed ALICE_2 image, not the name tables alone; the second name
list (`IDLR, FMR, RR, TR, FS, PLS, TLS, MMS, NMS, SMS, SNS, GPS, IMPS,
UPS, WPS, CISS, BT, GADGET, TFT, DRVBMT, FMT, DRMT, WMT, BRT, VRT, EMLST,
TST, VT, CARDAV, WNDRV, MBBMSDRV, L1AUDIO_SPH_SRV, MATV, MTV, CAL_LOW,
UDX, OBEX, AUX` @`0xBAD89+`) is the service-task subset. Stage-2 init:
Thumb `0x1000B414` (14 stub calls `0x1000BAxx` + `0x1000B800` bring-up
with ROM2 calls) → scheduler dispatch `blx 0x100429F0` (ARM context
switch: restore CPSR/SP, `LDM SP!,{r4-r12,PC}^`) — **not** a superloop.
Our port (`kernel/tasks.c`, `hal/irq.c` `ev_push/ev_pop`) mirrors this
shape; the remaining work is unwedging the PSRAM vector copy (§8 note)
so the scheduler can start in RAM boot.
Per-module **base timers** live in ALICE_2 (`CAL Timer`, `BT_Timer`,
`FMR Base Timer`, `GDD Base Timer`, `cc_base_timer`, `CISS_BASE_TIMER`,
`L4CTIMER`, `MM_ACCURATE_TIMER`, `RAC_Base_Timer`, `SIM_BASE_TIMER1`,
`SMS_BASE_TIMER`, `RRM_BASE_TIMER`, `MED base timer`, …) + primary
`BMT Timer` @`0x13FF4` — mirror with our GPT-tick timer service.

## 4. Peripheral map & board pinout (V)

MMIO literal-pool census in primary code (counts of exact addresses):
PMU `0xA0700000` family 84, RTC `0xA0710000` 82, LCD `0xA0450000` 73,
GPIO `0xA0020000` 68, CONFIG `0xA0010000` 62, USB `0xA0900000` 43+14 PHY,
CIRQ `0xA0060000` 31, WDT `0xA0030000` 30, ADIE_CIRQ `0xA0760000` 24,
MSDC0 `0xA0130000` 47, SFI `0xA0140000` 21, TOPSM `0xA0180000` 41,
SPI `0xA01E0000` 6, ABBSYS `0xA0720000`, ANA_CFGSYS `0xA0730000` 15,
PWM23 `0xA0740000`, AUXADC `0xA0790000` 13, GPT `0xA00C0000` 17,
KPD `0xA00D0000` 13, I2C `0xA0120000` (mislabelled PWM in our header), USART1/2/3
`0xA008/9/A0000`, CACHE `0xA0530000`, MPU `0xA0540000`, EFUSE `0xA01C0200`.
Base map cross-checked vs DZ09 `mt6261.h` (BTIF `0xA00B0000` and SEJ
`0xA0110000` exist in the header; stock xref for `0xA00B0000` is 11 hits —
mostly code-stream coincidences, verified per-site in §9).

### 4.1 GPIO pinmux decoded from stock board table (V)

Stock struct @ `0x10083C14` (applied by `0x1001024C` etc.), 4 bits/pin:
`MODE0=0x00000000 MODE1=0x11111100 MODE2=0x11111111 MODE3=0x11111111
MODE4=0x11111111 MODE5=0x11011111 MODE6=0x00221111`, plus
`PULLSEL0/1=0x0001F400/0x0020113F`, `PULLEN0/1=0x0001F7E9/0x00E0113F`,
`DOUT0/1=0x04000800/0x00000800`, `PUPDEN0/1=0xBC3E0000/0x000FE6C0`
(full decode in `HARDWARE_NOTES.md` §2). Alternate-function names from
DZ09 `gpio.h`:

| Pins | Mode 1 function | Meaning on A3 |
|---|---|---|
| 0–7 | IO (EINT0–6 on 0,1,2,4,5,6,7) | GPIO: 1=torch LED (HW-verified), 2=audio PA (our choice), 3=MCINS |
| 8 | IO/EINT7 (mode 0) | spare/EINT |
| 9 | EINT8 (mode 1); SDA is mode 2 | not I²C in stock config |
| 10/11 | U1RXD/U1TXD | UART1 (debug/console) |
| 12–16 | KCOL4..KCOL0 | keypad columns |
| 17–21 | KROW4..KROW0 | keypad rows |
| 22/23 | BPI_BUS2 / PI_BUS1 | audio PCM bus (PI) |
| 24 | BPI_BUS0 | audio bus |
| 25–31 | CMRST, CMPDN, CMCSD0, CMCSD1, CMMCLK, CMCSK, MCCK | camera reset/pwr/SCCB/MCLK + SD clock — **see §6.3: driver presence unproven** |
| 32–36 | MCCM0, MCDA0..3 | MSDC0 SD/MMC data+cmd |
| 37–39 | SIM1 SIO/SRST/SCLK | SIM1 (GSM boundary) |
| 40–42 | SIM2 SIO/SRST/SCLK | SIM2 (GSM boundary) |
| 43/44 | SCL/SDA | **I²C HW controller** (`0xA0120000`, §4.2/4.3) — sensors/FM/camera-codec candidates (§6) |
| 45 | IO mode 0 → LSRSTB mode 1 at LCD reset | LCD reset (critical, §5) |
| 46/47 | LSCE_B0 / LSCK0 | LCD chip-enable/clock; 47 also panel strap (pull-down) |
| 48/49 | LSDA0 / LSA0DA0 | LCD serial data (main) + LCD serial addr/data |
| 50 | LPTE (mode 1) | LCM TE (tearing) input |
| 51 | RESETB | reset line (M; no touch driver exists — §6) |
| 52/53 | EINT23 / EINT24 (mode 2) | **unused** — complete helper-call census in both corpora: zero consumers (agent-E §4) |
| 54/55 | AGPIO (mode 0) | analog-die GPIOs |

Struct neighbours (V): `+0x00=0xA7C00806`, `+0x04=0x0003EEC0` (undecoded),
`+0x44..+0x50` = byte table `81 82 84 8C 8D 8E 8F 90 91 92 93 94 95 9A AB AC`
(referenced via its VA `0x10083C58` @ `0x10033CFC`, `0x10038AB4`, `0x10038AE0`
— pin-byte table decoded by agent-3 §4.2: [0]=GPIO1 torch, [1]=GPIO2, [2]=GPIO4 strap, [3–12]=KCOL/KROW, [13]=GPIO26 CMPDN, [14/15]=GPIO43/44), `+0x54..0x5C=0xFFFFFFFF`,
`+0x60=0x041003C0`, sparse flag words at `+0x7C/+0x90/+0xB0/+0xD8/+0xE4`.
The `+0x44` users form a GPIO pin on/off pair (`0x10038A92` on /
`0x10038ABE` off: `GPIO_ModeSetup(pin,0)` then dir/data helpers
`0x10040574`/`0x100404CC`, pin = table[0] = `0x81`) ending with
`strb` to a flag whose pool value is `0xF00B8A84`. Similar pools
(`0xF008CFBC` CIRQ-mask save @`0x10013768`, `0xF00946CC` ring-buffer
struct @`0x10030014`, `0xF00A8444` @`0x1000D4A4`) recur — `0xF008/9/A/Bxxxx`
are **PSRAM RAM pointers** (agent-2: MAUI `.data`/tables live in PSRAM at runtime; flash pools hold `0xF00xxxxx` addresses whose contents are not in flash).

### 4.2 USB / MSDC / SFI / DMA / SPI / I²C / audio / UART (agent-4, V)

- **USB** (MUSB `0xA0900000` + PHY `0xA09108C0/C4`, CLK gate CTL1 bit2,
  UPLL `0xA0170140`): no static descriptor blobs — descriptors are
  **runtime-built** from a record table @`0x10066FA8` (3×20 B records;
  getters @`0x10013CD8/CE0/CE8`, same scheme as BROM). VID `0x0E8D`
  certain (@`0x10066FB6`); adjacent u16 `0x0001` is the only PID
  candidate (no contiguous VID:PID pair anywhere — stock PID likely
  `0x0001`, vs BROM download `0E8D:0003` and ours `0E8D:0003`).
  Strings: `Lava A3`×2 (mfr/product, stale bLength `0x1A` vs actual
  16 B — builder uses record word-length), `Mass Storage `,
  `COM(comm_if)`, `COM(data_if)` → **composite CDC-ACM + MSC**,
  EP0–EP4-capable, **MUSB DMA enabled** (INCSR2 `0xB0` / OUTCSR2 `0x58`
  @`0x10023D96`), IRQ-driven ISR @`0x1002A740` (stock vs our polled
  PIO). Soft reset `RSTCTRL 0x80→0`, `POWER=0x11`, `INTRUSBE=7`,
  `INTRINE|=EP0`; connect clears PHY_CON4 bit15 + sets [18:17]=3,
  PHY_CON0 bit11, DPPULLUP. USBDL: CHR_CON10 bit14 RST / bit15 SET
  setters @`0x10004BC4/BD6`; leave-path @`0x100281A4` (STRUP_CON2
  `0x0D`+bit8, CHR_CON9 low `0x37`) — matches our tail. BC1.1 fields
  exist (CHR_CON11 ids `0x43–0x49`) but no primary call sites found (U).
- **MSDC0** (`0xA0130000`, 28 literals; **no eMMC** — MSDC1 `0xA0270000`
  zero hits): init @`0x1001063C` — clear CLKACB bit7, `SDC_CFG` DTO
  `0x50<<24`, `CLK_CONDD|=1` @`0x10010656`, clear CFG bits[4:3];
  IOCON `0x01280000` @`0x1000E2F6`, PAD_CTL `0x22222`, divider fn
  `0x10011EE0`, 74-clock pulse @`0x1000EA5A`, **DMAEN toggled**
  @`0x1000EC14/EC80` (stock transfers by DMA; ours is PIO). Our CMD0
  timeout is therefore unlikely to be any single clock bit — see §9.5.
- **SFI/NOR** (`0xA0140000`): MAC_OUTL/INL @`0x10008DCC`, JEDEC check
  bytes `C2/20/16` @`0x10008CF4` (candidate list incl. Winbond
  `EF7016` in CMEM_ID_INFO; fitted-chip determination from that check
  path), GPRAM PIO. Remap `0xA0510000`; **stock `CACHE_OP=0x13`**
  (ours writes 3 in `start.S` — flagged discrepancy, check semantics).
- **DMA** base `0xA0070000`, stride `0x100`/channel; status @+0x00
  (2 bits/chan), +0x14 (bit15/bit2), +0x1C, +0x20 pinned at
  `0x1000CExx/0x1000DFxx/0x10011Dxx` sites; MSDC channel is a context
  byte at `ctx+0x3C` (value not isolated). LCD/USB/SD channel map TBD.
- **SPI** master (`0xA01E0000`): exactly 1 xref (IRQ handler
  `0x1000D46C` polling STATUS1 bits 30/31 + callbacks) and pins 26–29
  are muxed to **camera mode1**, not SPI mode4 — **SPI master unused
  on this board** (V). **I²C is a HW controller at `0xA0120000`**
  (agent-2 correction — our `mt6261.h` mislabels this base `PWM_BASE`;
  there are *no* PWM register writes in stock at any PWM base):
  status poll `+0x0C` bit15, enable `+0x20` (`strh 1` @`0x100491EE`
  area), clock gate CTL1 bit6 (on @`0x10049264/88`, off @`0x1002AA76`),
  pins GPIO43/44 = SCL/SDA mode1. Register names beyond status/enable
  still L (no DZ09 I2C header) — deep-dive in agent-3 §sensors.
- **Audio:** PMU_SPK fields 58 (CON0 EN) / 59 (CON7 bit8) / 60 + gain
  field 39, verified @`0x1001189A`; **AFE is `0x82CE0000`** (DZ09 says
  `0x82CD0000` — stock wins; **superseded: HW probe P7 in §14.2 shows
  `0x82CD0000` wins**), audio clock gate `0x82C00000`, PCM copied
  to DSP DPRAM `0x82200000/0x82100000` @`0x10044ECA`. ⚠ **Our
  `hal/audio.c` writes `0x82200000+0/8/0x24` = DSP DPRAM, not AFE
  registers** — tone path works via amp+PWM-ish content, but proper
  PCM needs AFE `0x82CE0000` setup + DPRAM downlink. GPIO2 PA-enable
  has no stock counterpart (stock amp control is PMU-only; stock ARM never
  writes AUDIODL `0xA0720000` — ABB audio regs are DSP-side, §13.6); no
  ringtone/melody strings in primary (tones via ALICE_2 media modules:
  `aud_player_*`, AAC/AMR/DAF/WAV parsers).
- **UART:** UART1 (`0xA0080000`) init @`0x100272B2` (LCR `0xBF→0x03`,
  escape `0x77`, XON/XOFF `0x11/0x13`); UART2 (`0xA0090000`) in same
  context table; UART3 absent (negative). UART1 pins GPIO10/11.


### 4.3 Power / clocks / WDT / GPT / CIRQ / EINT (agent-2, V/H)

- **PMU init** (`BL:0x100040C8` ≡ `MAUI:0x1000F800`, RMW16 throughout):
  `LDO_CON0(0xA07000C0)&=~1`; `VIBR_CON0(0xA07001B0)|=1<<11` +
  `VMC_CON0(0xA07001C0)|=1<<11` (SS_BYPASS — **vibrator = VIBR LDO**,
  motor on/off = this LDO, no PWM/GPIO); `VCORE_CON3(0xA070023C)`:
  clear `0x1F0`, set `0x120`, set b3 (VO_SLEEP=0x12≈0.85 V);
  charger block: CHR_CON0 HV_VTH=11/LV_VTH=0 + VCDT_HV_EN,
  CHR_CON1 CC_VTH=2 (3.40 V), CHR_CON4 CSDAC_STP=0, CHR_CON5
  BATON_TDET_EN + OV_VTH=1 (~4.25–4.30 V), **CHR_CON9 TD=3 (32 s
  charger-WDT — correction: not 1024 s)**, CHR_CON10 clear b6/b0/b4,
  **CHR_CON11 BC1.2 turn-on: b11 RST, b10 BB_CTRL, b7 IPU_DP, b6
  IPU_DM, b2 VSRC_DM** (@`0x1000417A`), CHR_CON12 b7/b6/b2;
  STRUP_CON0 THR_HWPDN_EN, STRUP_CON1 PGDET_DIS; SPK_CON3
  `(1<<14)|(1<<11)`, SPK_CON6 bits11:8=8.
- **PMU field dispatch:** generic write @`0x10005AD8`, table
  @`0x10008048` ≡ MAUI copy `0x10066690` byte-identical (74 entries, 6 B `{id,reg_off,mask16,shift}`, verbatim in agent-2 C.1):
  id15 = PMIC_CTRL10[6:4] (AUXADC enable), ids16/17/18 = ISINK
  EN/EN/STEP, id56 = KPLED EN, ids58/59 = SPK CON0/CON7, ids63–73 =
  CHR_CON9/11 fields. Resource table @`0x10008204`:
  `{0,0xA0700C00},{1,0xA0700C10},{2,0xA0700C20}`. Charger kick
  (`0x10004C74`): WR+EN, poll OUT, FLAG_WR.
- **RTC:** BBPU unlock `0x10026440` / latch tail `0x100264C4`
  (matches ours + AL_DOW:=TC_DOW copy step); OSC32CON setter
  `0x10028CC0` writes `0x1A57` then `0x2B68` then data (**correction:
  no stock `0x040F` constant write found** — ours writes DZ09 default,
  unverified in stock); POWERKEY1/2 @`0x1000684C`; time regs
  `+0x14..0x2C`, alarm `+0x30..0x48`; RTC tick handler
  `0x10026794` writes CII_EN=2 then =1. **ABIST correction:** the
  `0x100281A4` helper writes `0x37` to **ABIST_CON1 (`0xA0700024`)**,
  not PMIC_CTRL9 (`0xA0700A24`) as our `rtc_latch_power` tail does —
  HW-test both (boot works either way on current build; flag for §9.5).
- **PLL (BL1):** GPT4-µs delay (`ticks=26µs+(42µs+999)/1000`); sequence:
  CON2/CON3/EDDS=0, UPLL|=1, MPLL=mult<<10, MPLL_CON1=0,
  MDDS=1, MPLL|=1, +50 µs, PLL_CON4&=~4. Low path mult=5:
  `CLK_CONDA|=0x100, CONDh=0xD001, CONDC 0x8008→0xB620`; high path
  arg3→mult6 (`CONDA|=0x9100, CONDh=0xDA12, CONDC→0xB621`).
  (Register values H; "208/260 MHz" labels assume ×2 doubler — M.)
  MAUI never reprograms MPLL (FH registers only, modem boundary).
- **Clock gates:** SET=off / CLR=on (our header comments inverted).
  Direct sites (all CTL1): DMA b1, OSTIMER b8, USB b2, SEJ b0,
  UART1 b13/UART2 b14, I2C b6, MSDC b3 (refcounted). LCD/GPT/PWM/
  AUXADC-CONFIG gates go through RAM DCL path (values L). Complete per-bit table: agent-2 C.4.
  Analog `0xA0730000`: AUXADC_BCLK bit2, PMU_F26M bit4 (+0xC SET /
  +0x10 CLR). IOCFG: CONDD bit0 = MSDC select; CONDh bits6:4 = LCD
  mux read at `0x1002E762` (GC9106 init leaves mux=1, ST7735S mux=3).
- **WDT:** MAUI uses **16-bit** MODE/LENGTH (BROM 32-bit idiom is
  BROM-only); init `0x1000C9AA`: ENABLE=0+EXTPOL=0+EXTEN=1 (key
  `0x2200` always ORed), `RSTINTERVAL=0xFFA`, then ENABLE=1;
  `LENGTH=(arg<<5)|8` (255→`0x1FE8` ≈4 s; fatal arg1→`0x28`);
  RESTART `0x1971`; SWRST `0x1209`. No periodic kick found in MAUI (L).
- **GPT:** dispatcher `0x1004030C` (setup/set/start/stop, 16-bit
  accesses); prescaler code from freq switch, `DAT=16384/freq−1`
  (DZ09 M); **no hard-coded stock period** — our GPT1 5 ms tick is
  our own value, not stock. GPT4 free-run 26 MHz (CON b0).
  TOPSM USCNT (`0xA0180088`, 1 MHz) is stock's µs delay in MAUI.
- **CIRQ helpers** (DCL codes): Register `0x100409E4`, Sense
  `0x10040998` (sense=0 → SENS_SET/level at almost all stock sites —
  inverted vs DZ09 enum), Enable `0x10040A28` (MASK_CLR),
  Disable `0x1003FE40` (MASK_SET), Ack `0x1003FE9C` (EOIOH).
  Init `0x10013738`: MASK_SET0/1=`0xFFFFFFFF`. `IRQ_SEL`: never
  written (identity default). **DCL→HW mapping** (patch codes
  0x0D–0x11 removed, ADIE +48): 11→0x0B OSTIMER, 12→0x0C TOPSM(FM),
  14→0x13 DMA, 15→0x14 UART1, 17→0x16 UART2, 18→0x17 GPT, 19→0x18 EINT,
  20→0x19 USB, 21→0x1A MSDC, 23→0x1C LCD, 25→0x1E WDT, 27→0x20 RESIZER,
  28→0x21 G2D, 30→0x23 SPI, 36→0x29 ROT_DMA, 38→0x2B BTIF,
  48→ADIE-EINT, 49→ADIE-RTC, 51→ADIE-ACCDET. FIQ: never enabled (L).
  IRQ vector→SYSRAM `0x700087A0` (bootloader-installed, not in flash);
  dispatch is via RAM handler table (RegisterIRQ stores).
- **EINT:** register fn `0x10020794(code, debounce=r1, polarity=r2,
  handler=r3, arg5, pinmux_flag)` (main + ADIE 33–46): polarity b11,
  D0EN set, debounce **always constant `0x87FF`** when enabled
  (no per-pin counts in stock), 250-loop spin, INTACK,
  WAKE_MASK_CLR + MASK_CLR (ADIE). All callers pass runtime codes —
  **no constant EINT# registrations**; CHR/USB code is a RAM struct
  byte (L). Users: charger/USB EINT (`0x10024CF2`, BMT), `0x10036BAA`.
  ADIE sources (DZ09 M): PWRKEY, CHRDET, PMUOC, VBAT, CHRLDO,
  PMU_STATUS0–4, BAT_REMOVE, RTC, TP, ACCDET. Headset = ACCDET
  (ADIE3/DCL51) + AUXADC ch5 — see §6.1.

## 5. Display, keypad, LEDs (V — detail in HARDWARE_NOTES §3–5)

- LCD controller `0xA0450000`: `STA/INTEN/INTSTAT/START/RSTB/SIF_CON/SIF_TIM/
  SIF_CS/SIF_RDCTL/TEARING/GMC/ROI(0x80..)/LAYER0/FREERUN(0x240)/SIF_CMD
  (0xF80)/SIF_DATA(0xF90)`. Stock never polls `LCD_STA&1`; pacing is via
  `SIF_CS` bit[2:0] clear + readback. RAMWR start: `INTEN|=1`,
  `ROI_CTRL&=~(1<<15)`, `START=0` then `0x8000` @ `0x10029368`.
- Panels: ST7735S init @ `0x1002D38C`, GC9106 @ `0x1002D010` (byte-exact
  sequences in `HARDWARE_NOTES.md` §3.4–3.5; our `hal/lcd.c` matches).
  ID read @ `0x10029714` returns 1 iff ID == `0x89F0`. **Second** panel-ID
  path (`read_data3/4` strings @ `0x100296BC`) + `SANGLONG LCD` / `LCD PIN
  ID : %d` @ `0x1002D864` suggest a third/generic panel or factory path —
  to be pinned down in §9. `LCD_LISR`, `LCD_WFC_AUTO_0`, `LCD_Physical_Interface`
  are the stock names for the transfer-complete interrupt and write-frame-cache.
- G2D HW 2D accelerator present (`g2d_common_api.c`, `G2D ISR`, `GDC IMGDEC`)
  — candidate for µGFX blits; base/registers TBD (§9).
- Keypad `0xA00D0000`: matrix = KCOL0-4 × KROW0-4 (pins 12–21 above),
  `STATUS/MEM1..5/DEBOUNCE/ENABLE`. Stock read path @ `0x100202CC` packs
  `MEM2<<16|MEM1 → out[0]`, `MEM4<<16|MEM3 → out[1]`, `MEM5 → out[2]`
  (5×16-bit bitmap words, active-low per our HW notes); decode to
  `key_id` happens in the `DRVKBD` path via `0x1002B52C`. Our
  `hal/keypad.c` polls MEM. **Complete map extracted (agent-3 §5.2,
  HW-verified table re-expressed in stock index space
  `idx=MEMword*16+bit`):** MEM1(KROW0): b1=6, b4=4, b7=DOWN, b10=5;
  MEM2(KROW1): b3=1, b6=OK, b9=2, b15=9 (b0=3 is MEM2 b0);
  MEM3(KROW2): b2=7, b5=LEFT, b8=8, b14=RSK; MEM4(KROW3): b1=CALL,
  b4=RIGHT, b7=LSK, b13=#; MEM5(KROW4): b0=*, b3=UP, b6=0.
  (Full 25-position table incl. every unused bit: agent-3 §5.2.)
  Stock lookup `0x1002B52C` scans a 72-entry RAM table (filled by
  secondary, **not in ROM**; MEM5 bits8–15 unreachable). Debounce
  regs (`+0x18/+0x1C/+0x20`) are **never written** by stock (HW
  defaults); `KPD_ENABLE` written 0 only in deinit; no long-press
  logic in primary. **END/POWER is not a matrix key** — it is the
  analog-die sense bit via `0x10025CAC` (`[0xA0730048]` bit0).
- Backlight: PMU ISINK0–2 @ `0xA0700C00/C10/C20` (16-bit RMW, bits[6:4]=step,
  bit0=EN), KPLED @ `+0xC80`. Torch = GPIO1 (HW-verified; stock byte-table path names pin2 @`0x1006010E` — discrepancy, trust HW). Vibrator = **PMU VIBR LDO** (`0xA07001B0`, agent-2) — no PWM/GPIO motor driver needed.
- **SIF timing (agent-3, H):** `SIF_TIM` = GC9106 `0x00119910` /
  ST7735S `0x0010CC34` (fields [23:20]=1 both; [19:16] 1/0; [15:12]
  9/12; [11:8] 9/12; [7:4] 1/3; bit2 ST only); idle SIF_CS bit3=0,
  bit24=1, bits[2:0]=0. **ROI DMA sequence** (`0x1001CA60`, in order):
  START=1/0, INTEN=0, TEARING/GMC/FREERUN=0, ROI_CTRL=0, interface
  init, START pulse, `ROI_CTRL=0x80000011`, CMD/DATA addrs
  `0xA0450F80/90`, `ROI_OFFSET=0x04000400`, `ROI_SIZE=(h<<16)|w`,
  `LAYER0_CTRL=0x00100000`, OFFSET same, `LAYER0_PITCH=w*2`, then
  PIO window `2A/2B/2C` + `INTEN|=1`, `ROI_CTRL&=~(1<<15)`,
  `START=0→0x8000`, poll STA bit0 (timeout→error 6). LAYER1–3 never
  programmed; tearing/GMC/FREERUN always 0. FB = GDI heap buffer in
  PSRAM (no fixed address, no double-buffer in primary; 128×160
  RGB565 = 40,960 B, pitch 256). Full-frame window `(0,0)-(127,159)`.
- **Panels (agent-3, H):** three init streams — ST7735S-A
  `0x1002D38C` (MADCTL `36:D0`), **SANGLONG ST7735S-B** `0x1002D874`
  (identical except MADCTL `D8`, selected by GPIO4 strap via
  `0x1000D014` → PIN-ID byte `[0xF00B8A77]`), GC9106 `0x1002D010`.
  GC alt-ID `0x9108` @`0x10029710` (clean dword pool, `cmp` @`0x100296A8` — reliable per agent-E; earlier doubt was a conflated adjacent pool);
  PIN-ID helper `0x1002DDB4` (CMD `0x0A` + GPIO47 dance → `0x9C`);
  detection loop `main_lcd_id` max 2 tries, fallback GC(0)→ST(1).
  Ops tables: GC @`0x100BFAF4` (19 slots), ST @`0x100BFB44` (20
  slots), both 128×160. GPIO helpers: `40538=ModeSetup(pin,mode)`,
  `40574=DirSetup(val,pin)`, `404CC=DataSetup(val,pin)`,
  `3065C=Read(pin)` — all strip bit7 (`&0x7F`) from pin bytes.
- HW JPEG decode exists (`gdi_image_hwjpg_v2.c`) — no standalone JPEG HW
  base in our headers yet; image path goes through GDI/IMGDEC mutex.
- Fonts (V): four `ISO8859-1` bitmap sub-tables @`0xBAF90–0xBB208`
  (glyph-coverage string @`0xBB0DC`: Latin-1 set), char-map table
  @`0xBC487–0xBC75C`. MMI media extension registry @`0xBAE7D`:
  `.ab2 .3g2 .mp4 .ra .m3d .9slice .gif .png .jpg .mpg .svg .avi .abm
  .pbm .rm .bmp .cmp .vis .mav .ktx`. **Zero** raw PNG/GIF/BMP/MIDI/AMR
  files embedded (magic hits are decoder constants) — MMI images use
  MTK proprietary formats in the undecoded islands/chunk1.

## 6. Sensors & misc peripherals — the headline question

### 6.1 Analog sensors that definitely exist (V, already partly in FW)

- **Battery voltage/charger** via PMU AUXADC (`0xA0790000`) + EFUSE cal
  (`0xA01C0200`: valid bit1, slope `((>>10)&0x7F)-64`, offset `((>>2)&0x3F)-32`;
  enable = `PMIC_CTRL10` bits[6:4]=7 via field helper @ `0x10004040`).
  Dummy-read-all-channels pattern @ `0x10048F0C`. Our `auxadc_read()/
  auxadc_vbat_mv()` in `main.c` mirror this.
- **Charger detect/control**: `RGS_CHRDET` = CHR_CON0 bit5
  (@ `0x10004C44`, ours correct); `execute CHR_USB_EINT_HISR in BMT task`
  @ `0x1002071C`. No separate FET register — internal charger core
  (CHR_CON0/1/2/4/5/10/12 init values §4.3). BC1.2 turn-on sequence is
  in PMU init (CHR_CON11: RST→BB_CTRL→IPU_DP/DM→VSRC_DM). Charger-WDT
  kick helper `0x10004C74` (WR+EN, poll OUT, FLAG_WR); timeout TD=3.
- **AUXADC channels** (DZ09 M): 0=VBAT, 1=ISENSE, 2=CHRIN, 3=BATON,
  4=AUXIN4, 5=ACCDET (headset), 9=ClassAB, 12–15=touch XYZ. Stock
  reads are **12-bit** (`DAT & 0xFFF` @`0x1003B0B2`) with efuse-calibrated
  double math (slope `(ef>>10)&0x7F−64`, offset `(ef>>2)&0x3F−32`,
  scale `28000000.0`) — **not** DZ09's `5600*adc/0x3FF`; our integer
  `auxadc_vbat_mv()` is approximate, not stock-equivalent (M).
  BMT loop `0x10012D5C` (agent-2 C.7, exact): compares record field
  `v=u16[+18]` against **4821 / 7147 / 21745 / 21750** (and diffs
  +1/+2/+117 above 21750) — unit unidentified (not mV), implement
  verbatim. chr_type handler `0x10013DFC` posts event codes
  **0/1/14/16** (+15/13 in `0x10014004`), 50000-count gate @`0x10013F24`.
  **No plain mV low-battery constants exist in stock**; DZ09's
  3100/3800/4000 mV are DZ09's own. Charge tables (agent-2 C.2):
  current 160000…7000 (16, BL `0x10007F28`), HV/VCDT
  4200000…10500000 µV (16, `0x10007F68`), CV 3775000…4425000 µV
  (26, MAUI `0x100BA2B0`, xref L).
- **RTC** (`0xA0710000`): time regs `TC_SEC..TC_YEA` + `BBPU/WRTGR/PDN1/
  POWERKEY1/2/OSC32CON` tail — fully decoded, in our `rtc_latch_power()`.
  Alarm regs `+0x30..0x48` decoded (agent-2 §1.6); no decoded power-on-reason enum in stock.
- **Headset / accessory detect**: AUXADC channel-generic API + ACCDET
  ADIE EINT (§6.3) — channel assignment is runtime/HW-probe, no fixed
  pin/EINT found in either corpus.

### 6.2 FM (internal FSPI) / Camera (GC6133·GC6153) / BT — present; accel/touch/GPS — absent (agent-3, H)

Corpora searched: primary plaintext **and** ALICE_2 translated
(1.57 MB), binary case-insensitive, terms listed per item.

- **FM radio = MT6261-internal FSPI receiver @`0xA0260000`** (no
  external chip; `RDA5807/RDA5820/TEA5767/QN8035/BK1080/KT0830/Si470/RDS`
  all 0 hits). Transport: write `[+4]=reg,[+8]=val,[+0]=1` poll `[+0]!=1`;
  read `[+4]=reg|0x100,[+0x14]=0,[+0]=1` poll, data `[+0x0C]`.
  Reset sequence (regs `0x30/0x48`, delays 200) + **31-entry init
  table @primary `0x1008467A`** (6 B entries, opcodes
  WRITE/DELAY/DELAY+CHK/POLL/CTRL; verbatim in agent-3 §9.1) + final
  writes `9B=3, 60=7, 03=F6ED, 15=0D80, 16=0046, 17=092A, 60=000F`.
  Ready polls: reg `0x84` bit0, reg `0x64` bit1. Clock: CTL2 bit14
  (FM_BCLK) via `0xA0010328` CLR. No EINT/GPIO detect (antenna =
  headset lead by design). Strings `+EMFM:…`, `FMR Base Timer`.
  **Implementable now** from agent-3 §9.1/A.5.
- **Camera = GC6133 / GC6153 SCCB drivers in ALICE_2** (primary has
  zero camera code/xrefs). PowerOn probes SCCB reg `0xF0` expecting
  ID `0xBA` (GC6133; GC6153 compare not separately extracted, L).
  Full register-init tables verbatim in agent-3 §9.3 (GC6133: 101
  writes; GC6153: ~110 writes, bank-select `FE:*` pages).
  Transport: generic device-0 write (`dec 0xB9B8C→0x7E804`) →
  I2C-write helper or bitbang ×4 retries; **slave address is in a
  RAM device struct (`0xF014AFCC`+4) — must be probed on HW**
  (typical GC range, do not hardcode). CAM block `0xA0420000`
  clock/reset bit set in PowerOn (exact bit L); serial-cam
  `0xA0430000` touched in ALICE_2 only. Pins GPIO25–31 muxed
  (§4.1), pin-byte entry13 = GPIO26 CMPDN. **PCB population UNKNOWN**
  from firmware alone — probe reg `0xF0`==`0xBA` on hardware (§9.5).
- **Bluetooth**: stack present (BTIF transport in primary
  `0x10030054` drain + ALICE_2 A2DP/bond/coex) — full verdict in §11
  (BT wave). Agent-3: no chip-ID strings (`MT6611/BCM/CSR…` 0 hits).
- **Absent (proven negatives, both corpora):** accel/gyro/proximity/
  ALS/compass/HR/pedometer (`accel,gsensor,gyro,proxim,compass,kxsd,
  lis3,bma,mma845,bh17*,apds*,pedometer,heart*` — 0 hits; I2C2
  `0xA02A0000` 0 xrefs); touch (`touch,FocalTech,FT5,GT911,CST` 0);
  GPS/IRDA/CARDAV exist **only** as generic MAUI name-table entries
  (no driver code/xrefs — BT wave §11 confirms scope). Remaining
  unknown bytes are confined to still-compressed Chunk1/DCMGBODY.
- **Torch/LEDs/vibrator:** torch = GPIO1 pair `0x10038A90` (ON) /
  `0x10038ABC` (OFF) (+ toggle `0x1005D364`, bool-set `0x10058346`),
  pin-byte table[0]=`0x81`; sibling GPIO2 setter `0x1006010C`
  (audio-PA candidate, M). Pin-byte table fully decoded (agent-3
  §4.2): [0]=GPIO1 torch, [1]=GPIO2, [2]=GPIO4 strap, [3–12]=KCOL/
  KROW pins (copied @`0x100282CC`), [13]=GPIO26 CMPDN, [14/15]=
  GPIO43/44 SCL/SDA (no primary consumers found). ISINK levels:
  step indexed by exact-match curve `{4,8,12,16,20,24,32,40,48}→{0..8}` (§13.3, solved). Vibrator: **no
  driver found in either corpus** (0 `vibrat/motor` hits; PWM bases
  0 xrefs) — only the PMU VIBR LDO rail exists (§4.3); motor control
  (if any) is in Chunk1 or absent. Probe VIBR LDO toggle (§9.5.4).

### 6.3 Headset / SD / SIM detect (agent-3 §7, M/U)

No fixed EINT→peripheral assignments in either corpus (EINT helpers
generic; no `0xA0060318` EINT_MASK literal; ADIE CIRQ 0 xrefs in
primary per agent-3 — note agent-2 found ADIE helpers dispatched via
DCL48–51, so ADIE EINT *infrastructure* exists, assignments are
runtime). Headset: AUXADC channel-generic API in stock (channel in
request struct, no fixed constant) + ACCDET ADIE source (agent-2) —
channel must be HW-probed. SD detect: none found (presumably
command-timeout/DAT3 in FS driver). SIM detect: GSM boundary.

## 7. Filesystem, FTL, NVRAM (V — fully reconstructed)

**FTL format (decoded):** `0x2B5000–0x2FE000` = 73 blocks × 4 KiB (+2
backup/LID-pool blocks at `0x2FE000–0x300000`; RE2 E3).
Block header (first 32 B, rest `0xFF`): `u16 seq/generation`, `u8 0`,
`u8 type` (NOR commit stages `FF→FD→7D/BD→3D→39`, `0xFD`=free), then
7 × u32 logical-sector entries for the block's 7 data sectors
(512 B each): valid iff top byte `0xC0` (logical = entry & 0xFFFF),
`0x00…` = invalidated duplicate, `0xFF…` = erased slot.
445 valid mappings, 0 duplicates, 13 suppressed duplicates, free
blocks at `0x2D8000/0x2D9000/0x2E0000/…`; logical 0–464 mapped,
465–473 erased tail. Reconstruction: place each valid sector at its
logical number. Partial block `0x2C7000` (type `0x3D`) is a GC remnant.
Bootloader FTL driver = `bl_FTL.c` asserts in EXT (`flash_disk.c`,
`combo_flash_nor.c`); primary FS task = `FS`. FLASH_INFO in the GFH
chain confirms FTL start `0x2B5000`, size `0x49000`.

**FAT12 volume:** FAT starts at FTL logical 1 (BPB physically
@`0x2C3A00` = logical 1, entry `0xC0000001` in block `0x2C3000`):
OEM `FileSys `, 512 B/sector, 1 sec/cluster, reserved 1, 1 FAT ×2,
128 root entries, 474 sectors, media `0xF8`, sig `55AA`, vol-id
`0x4A210001`, label `NO NAME`. FAT @ logical 1–2, root @ 3–10
(sectors 6–11 unmapped/erased — root actually used in logical 4–5),
data from logical 12, 463 clusters. Census: 10 free, 1 bad (`0xFF7`),
65 EOC, 389 links. Logical 0 (phys `0x2C3400`) is an **MBR** (agent-E): 446×`0x4D`
  (`M` code fill) + partition entry @+446 `{boot=0x80, type=0x01
  FAT12, LBA=1, count=474, CHS cyl=474}` + `55AA` — explains BPB
  `hidden=1`. EXT `bl_FTL` is only combo-partition byte→sector
  translation; the real FTL engine is primary (mount scan
  `0x10021B20`, repair `0x10021E50`, normalisation `0x10035588`,
  type writer `0x10038EB4`, GC `0x100259DA`). Block types are NOR
  bit-clearing commit stages `FF→FD→7D/BD→3D→39` (→`21`-family→`FF`
  free); seq is a u16 global counter. Full reader/writer recipe:
  agent-E §1.
Root: `@SMSSimCust` dir (clus 417), `@BT` (420), `NVRAM` (2),
`Ninja_Log.txt`/`DangerDash_Log.txt`/`AirStrike_Log.txt` (16 B ea.,
the stock games), two JPGs (7414 B @428–442, 5856 B @443–454; real
`FFD8FFDB` JPEGs). `@BT`: `DEVDB` 1082 B, `COD` 484 B.
`@SMSSimCust`: two `.DAT` (200 B/100 B, digit-bearing names redacted).
**Never parse this region linearly** — physical root @`0x2C4000` reads
`0xFF`; only the FTL-reconstructed logical image is real.

**NVRAM** (`NVRAM/` subdirs; **values redacted — names/sizes only**):
`NVD_IMEI` (clus 3): `MP0B_001` 24 B, `ST33A004`/`ST33B004` 380 B ea.
`CALIBRAT` (4→96): 20 files `MT1F_000` 130 B … `MPA8_000` 1354 B
(RF calibration LIDs). `NVD_CORE` (5): `MT00A000`/`MT00B000` 108 B,
`CA00_000` 6 B. `NVD_DATA` (6→310): `PACKALID` 12037 B, `INFOALID`
1438 B, + 20 `MPxx/MTxx/MMxx` files (largest `MP0H_006` 48000 B,
`MP0C_003` 44000 B — phonebook/SMS/profile stores, semantics UNKNOWN).
Repeated physical `NVD_IMEI` headers @`0x2BDC40, 0x2C0A40, 0x2C9240,
0x2CD840, 0x2EEA40` are FTL generations of the same directory entries
(one garbled @`0x2D2C40`) — live generation is FTL-state-dependent.
**Backup pool** @`0x2FE000–0x300000`: packed LID defaults
(`u16 tag` + name + `u32 size` + `"NNN:"` + data), entries `MT1F`…
`CA00` — factory-default restore image. **LID default table** in
primary @`0x0C13B0–0x0C2110`: 105 records × 0x20 B
(`MT1F/000` … `CA00`, names+versions) matching the FS files.
This entire region is device-unique/stateful — **preserve bit-for-bit**;
our FW should treat it read-only (implement FTL *reading* only if ever needed).

## 8. Secondary ALICE image (`0x100C33DC–0x102B478C`) — 3 chunks (V/S)

GFH file_len `0x1F13B0`, **FILE_INFO only** (jump_offset=0 — not directly
executable). Descriptor @`0xC3414`:
`{self=0x100C33DC, chunk1=0x100C3428, 0, DCMGBODY=0x1016CC20,
ALICE_2=0x1017F5E0}`. Chunk1 header @`0xC3428`:
`u32[0]=1, [1]=3 (chunk count), [2]=0x18, [3]=0xA97DE (compressed size),
[4]=0, [5]=0x166FDC (uncompressed size)` + descriptor motif
`5C 00 00 40 00 <size16>`; data @`0xC344C`.

- **Chunk 1 / sec-main** (`0xC3440`, type3, packed `0xA97DE` → unpacked
  `0x166FDC` ≈1.47 MB, dest `0xF02684CC`): **same LZMA1 core** but the
  encoder used a **preset dictionary = boot RAM history**
  (`0xF00E8BEC`, `0x17F8E0` B). Zero-dict decodes only **361 B** then
  fails on out-of-range distance (verified in liblzma **and** Unicorn
  emulation of MTK's decoder). Tested preset candidates (primary image,
  flash slices, mirrors): 77–856 B, all wrong. **Unblock (HW probe):**
  dump RAM `0xF00E8BEC..0xF02684CC` pre-decompression on device, feed
  first `0x17F8E0` B as liblzma `preset_dict` (script in agent-6 §8).
  Contents UNKNOWN until then (expected: bulk ROM2 code, remaining
  15 language packs, GSM/DSP — §9.7). **Superseded: §13.1 decodes
  sec-main fully statically (preset dict = ALICE_2 HW output).**
- **Chunk 2 DCMGBODY** (`0x16CC20–0x17F5E0`): **DECODED (V)** — 5 LZMA
  chunks A–E (ROMINFO entries @`0x16CCA8`): A header/table (9108 B),
  B binary (29504 B), C IRQ/task code (15384 B: NULL/CTIRQ/DMA/MSDC/
  KBD/ACCDET handler names), D `MTK_ENCODER/PROTECT` (64008 B,
  boundary), E **iMelody** (21644 B). Dests `0xF03F8B40/F03E12C0/
  F01761A0/F03E89A0/F03E12C0`. Outputs `alice_out/chunk62..66_*.bin`.
- **Chunk 3 ALICE_2** (`0x17F5E0`): **DECODED (V)** — donnm/mtk_fw_tools
  `unalice.py` format: `ALICE_2\0`, base `0x1017F608`, mapping VA
  `0x102A5020`, dict VA `0x102B0FEC`, range regs `[4,6,7,8,9,11,12]`
  (+16 appended), blocksize 64 B, mapping 12,275×u32, dictionary
  7,178×u16, stream ends exactly at `0x2B4800` (LAVAMOD2).
  **Output 1,571,070 B** Thumb code (entropy 6.96). A BL/BLX-retranslated
  variant (91,816 BL + 26,544 BLX, 1,571,040 B) is the disassembly-ready
  image for BT/GSM waves: `/tmp/opencode/re_work/alice2_decomp_translated.bin`.
  Runtime VA base confirmed by BT-1 anchors: `VA = dec_off + 0x1024C800`
  (e.g. dec `0x55410` → `0x102A1C10`) — the same RAM region agent-6 lists
  as LZMA scratch segment-2.
  Contents: OS/KAL services, telephony-adjacent timers/tasks, phonebook (`mmi_phonebook_*`), SMS, audio/video
  players+recorders+parsers (AAC/AMR/DAF/WAV), GDI GIF, file manager,
  **BT A2DP**, engineer-mode comms (`+ECHIP:MT6261M`, `+EMFM:`),
  Gameloft framework. No UI menu vocabulary/fonts in ALICE_2 (see §9).
- **Islands A/B** in primary (§3) are the same DCMG/ALICE_1 family
  (descriptor motif identical) — unresolved, likely fonts/resources/
  language packs/DSP patch.

**Loader chain (generator for chunk1/2/islands):** `alice.c`
@`0x10019E08` → wrappers `0x10019DC4`/`0x10019DD8` (load chunk ptr from
descriptor+0x10, call builders `0x1001B3D8`/`0x1001B44C` with mode
`0x66`; modes `0x64–0x67` select workspace sizes `0x80000…0x1000…`) →
engine `0x1001D314`/`0x1001D3C4`. Reset calls `0x10019DD8` then
`blx 0x1024C948` (ROM2 VA range — decompressed image lives in a PSRAM
bank alias `0x1024xxxx`; exact dest mapping UNKNOWN). **Next RE step (agent-6 done for islands/DCMG):** sec-main needs the
RAM preset-dict dump above; engine pseudocode is in agent-6 §5/§6.

**GSM boundary (corrected):** ALICE is **not** pure modem — ALICE_2 is
MMI/OS code (above). The GSM protocol proper is interleaved in the same
ROM2/ALICE_2 code (`MSG_ID_GAS_DATA_IND`, `cc_base_timer`,
`SIM_BASE_TIMER1`, AT strings `AT+EKEY/AT+CKPD=200/AT+VG/AT+CHLD=0` in
ALICE_2; primary has ~no AT strings) + presumably chunk1/DSP. Exclusion
for now = no L1/L2/L3 protocol RE; MMI-facing surfaces (`SMS Q`,
phonebook, `+EMFM:`/`+ECHIP:` test channels) are documented only.

Blocking note for our own boot: `hal/irq.c` wedges writing the vector
table to PSRAM `0x0` in RAM boot (after `[IRQ] pre-copy`, before `wrote0`)
despite the BROM-style `REG32(0xA00500E0)=0x001F0000` pre-enable — stock
does the same remap successfully from flash, so the difference is
RAM-boot context (EMI/clock state left by simple_da), not the sequence.
Agent-1 detail: stock **EXT** performs the mode-3 write (`0x10008B3E`,
conditional), MAUI reset itself never writes `EMI_REMAP` — it assumes
bank 0 is RAM and its low vector literals (`0x22C…`) depend on it. In RAM
boot neither EXT nor that handoff ran, so our `irq_init()` must establish
mode 3 *and* the EMI enable/clock state simple_da left behind — that
state difference is the prime suspect for the `0x0` write hang.

## 9. Open questions / next probes

1. **Sensors/FM/camera presence — ANSWERED in firmware (agent-3):**
   FM = internal FSPI (no external chip, §6.2); camera GC6133/GC6153
   SCCB drivers present in ALICE_2 with full init tables (PCB
   population still HW-probe: reg `0xF0`==`0xBA`); accel/gyro/
   proximity/ALS/compass/touch/GPS/IRDA proven absent in both corpora.
   Remaining: BT chip/transport (BT wave, §11), camera slave address
   (RAM struct — HW probe), Chunk1 contents (agent-6).
2. **ALICE:** chunk1/DCMGBODY/islands decode via engine `0x1001D314/0x1001D3C4` (agent-6 running); ALICE_2 done (§8);
   decompress and inventory (expect modem/DSP — boundary only).
3. **FTL format:** decode `0xC000xxxx` entries (page/programme mapping),
   NVRAM record sizes around each `NVD_IMEI`/`CALIBRAT` name.
4. **Keypad map:** extract KROW/KCOL→key table from `DRVKBD` code path
   (MEM1–5 bit → key_id in `hal/keypad.h`).
5. **G2D/IMGDEC bases:** find G2D register literals near `g2d_common_api.c`
   asserts; MSDC0 clock gate final bit (our SD CMD0 still times out).
6. **Panel #3:** `SANGLONG LCD` path @ `0x1002D864` — third panel? strap?
7. **Vibrator/headset:** vibrator = PMU VIBR LDO (solved, §4.3);
   headset = ACCDET (ADIE EINT DCL51 + AUXADC ch5, §4.3/§6.1).

## 9.5 Hardware probe plan (run on device, RAM boot, USB console)

For each item: expected result if hardware present, and the safety bound.
All probes are read-only first; never drive a pin whose load is unknown.

1. **I²C scan on GPIO43/44** via the HW controller `0xA0120000`
   (enable `+0x20`, gate CTL1 bit6, status `+0x0C` bit15 poll per
   agent-2; fall back to GPIO bitbang if the register map resists):
   probe 7-bit `0x08–0x77`, record ACKs. Candidates by common
   MAUI parts: FM receiver (RDA5807 `0x10`, TEA5767 `0x60`, QN8035 `0x19`),
   accel (KX022 `0x1E/1F`, LIS3DH `0x18/19`, BMA250 `0x18/19`, MMA8452
   `0x1C`), ALS/proximity (APDS9930 `0x39`, BH1750 `0x23/5C`), camera SCCB
   (responds on D0/D1-style addr, usually `0x20/21/30/42`…). Any ACK →
   read WHO_AM_I/ID reg and match against stock driver constants (§9.1).
2. **SPI dump**: read `0xA01E0000` regs `CON0/CON1/CMD/STAT1/STAT2` at boot
   (stock leaves them configured); compare with the `0x1000D46C` handler's
   expected initialisation. If CS pins are GPIO-driven, idle CS high during
   dump. A floating MISO (`0xFFFF`) with no device clocked = no SPI slave.
3. **EINT/GPIO readback**: with board table applied, read `GPIO_DIN0/1`
   for pins 0–55 (idle levels) — pulled-up vs pulled-down vs floating
   tells which pins have external loads (headset detect, SD detect usually
   have definite pulls). Cross-reference with stock EINT_CON enable mask.
4. **Vibrator LDO test**: toggle VIBR_CON0 (`0xA07001B0`) bit11/EN via
   the PMU field helper and confirm motor runs (no PWM involved).
5. **AUXADC channels 1–4**: sample all (with the dummy-read pattern) and
   log — charger-thermistor/headset/SIM-detect channels reveal themselves
   by voltage response to charger plug / headset insert.
6. **PSRAM `0xF00xxxxx` pointers** — resolved statically (agent-2):
   RAM-resident `.data` addresses; no probe needed. (Kept for history.)

## 9.6 Ordered implementation checklist (from this RE)

1. **Unwedge `irq_init()` PSRAM vector copy** (RAM boot): DONE for
   flash context (RUN=15/TICK climbing via USB `i`; NB `SCH=` field now
   reads `xSchedulerRunning`); RAM-boot half still open (§8).
2. **Keypad map table**: extract stock `DRVKBD` MEM-bit → key decode
   (`0x100202CC` read path → `0x1002B52C`); settle the 25-vs-20-key
   question; wire `hal/keypad.c` enum to match.
3. **SD bring-up**: find missing MSDC0 clock/LDO/padmux piece (§10 table);
   CMD0 answering is the gate for any FAT work.
4. **Hardware probes** (§9.5): I²C scan GPIO43/44, SPI register dump,
   GPIO idle-level readback, AUXADC channels 1–4 log. Record results here.
5. **Sensor/FM/camera drivers** — only for devices the probes prove present;
   implement as `hal/i2c.c` (bitbang, DZ09 `sw_i2c.h` pattern) + device files.
6. **Vibrator**: implement via PMU VIBR LDO field writes (`hal/vibrator.c`,
   2 functions) once probe 4 confirms polarity/duration limits.
7. **Audio PCM path** (AFE downlink) for tones/music beyond the amp ping;
   WAV asset format from `0xBD768` resource is the starting point.
8. **G2D blits**: decode G2D base/registers (§9.5) for µGFX acceleration;
   fallback stays PIO SIF today.
9. **Sec-main unblock (HW)**: dump RAM `0xF00E8BEC` (0x17F8E0 B history)
   before `F_ca` decompression, decode sec-main with liblzma preset dict
   (§8) — unlocks Chunk1 contents + GSM L1/DSP (§12).

## 9.7 GSM wave plan (last — after BT + ALICE chunk1)

Prerequisites: ALICE chunk1/DCMGBODY decode (agent-6, §8) — GSM DSP/L1
almost certainly lives there; ALICE_2 gives the L3/L4/task surface.
Reference (cloned): OsmocomBB @ `/tmp/opencode/osmocom-bb` (GitHub mirror;
gitea needs auth) — `src/host/layer23/src/mobile/` (`gsm48_rr/mm/cc/ss`,
`gsm411_sms`, `gsm414`, `mncc*`, `primitives`), `src/shared/libosmocore`
(`gsm48_ie`, `gsm0480`), `sap_proto.c`/`sap_fsm.c` (SIM-Access-Profile
over BT — the BT/GSM crossover). Key headers for mapping:
`src/shared/libosmocore/include/osmocom/gsm/` (`gsm48.h`, `gsm48_ie.h`,
`gsm0480.h`, `gsm0411_smc/smr.h`, `lapdm.h`, `prim.h`, `comp128.h` (SIM
A3/A8), `protocol/`), `src/host/layer23/include/osmocom/bb/mobile/`
(`gsm48_rr/mm/cc.h`, `gsm480_ss.h`, `gsm411_sms.h`, `mncc*.h`,
`primitives.h`, `tch*.h`). Calypso L1 DSP sources under `src/target/`
(`target_dsp/calypso`, `target/firmware/calypso/dsp.c`) are for
L1 structure analogy only (MTK DSP differs). Use it as **protocol-structure
reference** (message/IE layouts, state machines), not code identity —
MTK MAUI's stack is Nucleus tasks (`L1/L1_2, LLC, RR, CC, MM, GAS, SMSAL,
RAC, RRM, RATCM/RATDM, EXT_MODEM, SIM/SIM_2, MBBMSDRV2`), to be mapped
task-by-task. Wave questions: (1) L1/DSP location + DSP load path
(`0x82000000` DPRAM/AFE, TDMA/FCS peripherals `0x83000000`); (2) RR/MM/CC/
SS/SMS message-ID inventory (`MSG_ID_*` strings in ALICE_2/chunk1);
(3) SIM/USIM driver interface (pins §4.1, AKA file access); (4) GPRS
(RLC/MAC, queues) + TCPIP boundary; (5) AT-command surface (`AT+CKPD`,
`+EMFM`, engineer channels) vs OsmocomBB `sap`/`mncc` primitives.

## 10. Implementation roadmap (mapping stock → our firmware)

| Stock subsystem | Our file(s) | Status |
|---|---|---|
| Boot/power/RTC latch | `main.c:rtc_latch_power` | ✅ HW-verified |
| LCD ST7735S-A/B + GC9106 + backlight | `hal/lcd.c`, `main.c:backlight_set` | ✅ HW-verified; stock ROI DMA sequence + SIF_TIM values extracted (§5) for DMA path |
| Keypad matrix | `hal/keypad.c` | ✅ complete map extracted (agent-3 §5.2); debounce = HW defaults (no stock values) |
| USB CDC-ACM console | `hal/usb_serial.c` | ✅ HW-verified (ours CDC-only PID 0x0003; stock = composite CDC+MSC, runtime-built descriptors, PID cand. 0x0001, MUSB DMA — §4.2) |
| AUXADC battery/charger | `main.c:auxadc_*` | ✅ HW-verified |
| Audio amp (PMU_SPK) | `hal/audio.c` | ⚠ amp works, but our AFE writes hit DSP DPRAM `0x82200000` not AFE regs `0x82CE0000` (§4.2) — fix before PCM tones |
| Torch GPIO1 | `hal/torch.c`, `main.c` (USB `t`); UI: RSK softkey on homescreen | ✅ HW-verified |
| SD/MSDC0 | `hal/sd.c` | ❌ CMD0 timeout on HW. Stock init @ `0x1001063C`: clear `MSDC_CLKACB_CFG`(MSDC+0x80) bit7, `SDC_CFG` DTO=`0x50`<<24 via field helper `0x10037248`, `CLK_CONDD`(IOCFG+0xC) `|=1` @ `0x10010656`, clear `MSDC_CFG` bits[4:3]. Our driver already does CLKGATE_CTL1 bit3 + CLK_CONDD bit0 + DTO — so the missing piece is **not** those bits alone (candidates: ANA_CFGSYS LDO for SDVMC, pad mux for pins 31–36 at runtime, or no card inserted). Pin mux for SD is already mode-1 in the board table. |
| IRQ/CIRQ+GPT tick, FreeRTOS | `hal/irq.c`, `kernel/` | ✅ flash-context HW-verified, default build ON (`SCHEDULER.md`); RAM-boot/simple_da PSRAM context still caveated (§8) |
| I²C controller `0xA0120000` (GPIO43/44) | — new `hal/i2c.c` | 🔄 HW controller proven; transfer helper offsets known (status +0x0C, enable +0x20, data port — agent-3 §8); full reg map UNKNOWN |
| SPI `0xA01E0000` | — | ✅ proven unused on this board (pins 26–29 = camera mode1; 1 xref = IRQ handler shell) §4.2 |
| Camera GC6133/GC6153 (SCCB) | — new `hal/camera.c` | 🔄 drivers+tables in ALICE_2 (§6.2); slave addr + PCB presence = HW probe (reg F0=0xBA) |
| Vibrator | PMU VIBR LDO `0xA07001B0` | ❌ HW-tested: LDO enables (status bit), **no vibration — motor not populated** on this unit; no driver in any corpus (§14.2 P5) |
| FAT12 internal FS | read-only reference | FTL-mapped; logical FS has @BT/@SMSSIMCUST/NVRAM/games/photos (§7). SD is the writable FS target. |
| FM radio (internal FSPI `0xA0260000`) | — new `hal/fm.c` | ✅ transport + 31-entry init table + reset sequence extracted (§6.2) |
| Bluetooth (on-die, BTIF) | — new `hal/btif.c` + BT stack | ✅ transport/HCI/patch/profiles/persistence extracted (§11.0–11.2, BT-1..3) |
| GSM stack | — (new, last) | ✅ mapped (§12): L1/DSP in sec-main (blocked on RAM preset-dict HW dump), L2/L3 task/timer map vs OsmocomBB, GPRS data plane not created, AT surface inventoried |

---
*Detail sub-reports (boot/flash, power/clocks/IRQ/GPIO, LCD/keypad/sensors,
USB/SD/audio, OS/MMI/FS) are merged into the sections above; raw evidence
(string catalogues, xref dumps, ALICE outputs) lives in
`/tmp/opencode/re_work/` during the investigation. Key evidence files:
`alice2_decomp_translated.bin` (BL-translated ALICE_2, §8),
`alice_out/` (chunk1/island decompression outputs + manifest, agent-6),
`fat_logical.img` + `ftl_map.json` (FTL-reconstructed FS, §7),
`strings_ascii.txt` / `alice2_strings.txt` (string corpora),
`bt_DEVDB.bin`/`bt_COD.bin` (redacted-structure BT files, §11).*

## 11. Bluetooth stack (complete — BT-1/2/3 waves)

Sub-reports: `07_bt_chip_transport.md` (§11 chip/transport/HCI), `08_bt_profiles.md` (§11.1.5), `09_bt_fs_ui.md` (this section). Headline: full BT in
ALICE_2 (A2DP, bonding, `BT_Timer`), transport via **BTIF
`0xA00B0000`** in primary (TX drain @`0x10030054`: status `[+0x14]`
bit7, byte-wise FIFO `[+0x00]`, `[+0x04]=1` on empty). GAS carries only
the L4-facing BT **AT** channel (`+EBTAT:`, `MSG_ID_GAS_DATA_IND/REQ`,
BT ctx+43 = `current_uart_for_l4`, module ids 159/202) — HCI itself
never uses GAS/UART (GSM-2 §6.3).
Chip-info descriptor @`0x100BD425`: `=MT6261`, `BT3.0`,
`121218_A1_121218` — the **integrated BT 3.0** (confirmed H, BT-1 §1.3)
controller identity (do not treat the tag as a part number); BT-1
confirms transport/power/HCI sequence.

### 11.0 Chip & transport (agent BT-1, H) — on-die MT6261 BT core

**Verdict: Bluetooth is integrated in the MT6261 SoC; there is no
external BT chip.** Evidence: platform ID hardcoded `0x6261`
(*(alice init @+0x66752; all `0x6601/6612/6616/6626…` branches dead);
CONFIG clock gates `PD_BT_26M/BT_BUS/BT_ARM7` set `0xA200` (+
`[0xA0010328]=2` BTIF clock, `[0xA0180804]|=0x44`); no BT/UART2/SDIO
pins muxed in board table (GPIO20=KROW1, GPIO48=LSDA0); chip-name
searches (`MT661x/BCM/CSR/Broadcom…`) zero in both corpora.
**BR/EDR only, no BLE** (no LE builders/events; `BT3.0` is a feature
string, tag `121218_A1_121218`).

- **Transport = BTIF (`0xA00B0000`)**, driver entirely in primary
  (ALICE_2 never touches MMIO; it enqueues ME nodes → TX ring →
  BTIF drain). Registers (u16): DATA+0x00, CTRL+0x04 (0=off,1=RXIE,
  3=RXIE|TXIE), INTSTAT+0x08 (events 0=TX service, 2=TX-empty,
  4=RX, 12=RX+read+0x4C), STATUS+0x14 (bit0 RX-ready, bit6 TX-ready),
  +0x48=1, +0x4C=1→3 at init. Init `0x10028700` verbatim (BT-1 §3.1):
  ring pair from alice getter (cap 132, ids `0x55CB/0x55CC`, module
  `0xCA`), DMA channels 15/16 via `0xA0071014/0F14`, CIRQ ch38
  (DCL38→HW0x2B) wrapper `0x1002C270` → body `0x1002C20C`.
- **HCI init:** Reset/SetEventMask (MT6261 path sends Set-Event-Mask
  `0x1001` when ID≠0x6601 — send Reset first, then mask), then the
  ROM script table @primary `0x10066F40` (3 B entries
  `{opcode,len}` + `FFFF` term): `FC1A(6) FC7F(1) FC1B(1) FC75(16)
  FC76(3) 0C0A(1) 0C26(2) FC72(1) FC79(6) FC7A(7) FC7C(2)` — parm
  bytes come from a runtime queue buffer (NVRAM-derived, filler not
  isolated); VS coex `FCD1[4,0,0,3] FCD2[flag] FCD0[40,0,5,80,flag,
  FF,0,0] FCD3[a,b] FC1E FC7C`. Builders are ME-style with
  XOR-obfuscated opcodes (BT-1 §5.1–5.2 verbatim).
- **Patch download:** `0xFCC4` VS chunks ≤0xF0 data bytes from
  `X:\\mt6261\\mt6261_patch_e1_hdr.bin` (SD, skips 30 B header;
  newer-of-SD/flash by build-time compare) or flash blob
  @`0x1007C9E6` (29,224 B). Full checklist: BT-1 §11.

### 11.1 Persistence (agent BT-3, H structure, values redacted)

- **`@BT\DEVDB`** (1082 B): `u16 count` + 40×27 B records.
  Record: `+0` BD_ADDR(6), `+6` const `0x00`, `+7..22` link key
  (16 B, opaque — copy verbatim), `+23..24` const `0x0000`,
  `+25` const `0x05`, `+26` type (`3`⇔CoD major 4 Audio/Video,
  `4`⇔major 2 Phone). This dump: **8 bonded** (5 A/V, 3 Phone).
  No device names stored. Empty slot = all-00/all-FF/unmapped.
- **`@BT\COD`** (484 B): `u32 count` + 40×12 B records:
  addr(6) + flag u16 (opaque, bonded-trusted correlation M) +
  CoD u32 LE (24-bit; major `(v>>8)&0x1F`). This dump: **16 devices**
  (bonded subset also in DEVDB). Distinct CoDs incl. `0x5A020C`
  (Phone ×5), `0x240404` (A/V ×3), `0x1A0424`, `0x2A410C` (Computer)…
- Accessors in ALICE_2 (pattern H, API names M); primary has no
  DEVDB refs. **No identifiable BT NVRAM LIDs** (105-entry LID table
  @`0x100C13B0` has no BT-attributable codes — H negative with
  candidates flagged in BT-3 §5.2); BT state lives in these FS files.

### 11.1.5 Profiles (agent BT-2, H unless noted)

Inventory (ALICE_2 + primary; single BT service task carries the stack —
no per-profile tasks): **GAP** (inquiry/paging/bonding, BTBM scan modes
ctx+9: 0=off/1/2, Toshiba role-switch workaround), **SDP server** (10
local records, table @primary `0xBF70C`: 63 entries ×12 B
`{attr_id,len,ptr}` + 467 B shared DER pool @`0xF038CCEC`; verbatim in
BT-2 §2.2), **SDAP client** (searches AVRCP-Target `0x110C`, SPP
`0x1101`, GAP `0x1203`; req struct ≥0xA1 B, 5000-tick timer), **L2CAP**
(ConnectRsp traces; PSM compares 5 / `0x17` AVCTP / `0x5E`; buffer
960 = `0xF<<6`), **RFCOMM** (8 DLC states `RfDlcState*`, maxFrameSize
trace), **A2DP source** (phone→headset; `aud_bt_a2dp.c` glue +
`a2dp_codec_mutex`; **SBC caps copied from peer at runtime — no static
capability array in either corpus**; AAC/aptX 0 hits as BT codecs),
**AVRCP/AVCTP controller** (max operand 19 B, reject byte 8, 520 B conn slots, `[AVC][TIMER]` traces),
**HFP/HSP family SCO** (`ConnMgrCreateAudioLink` type-select `0x3C8→2 else 0`, packet byte `0x24`, retry/role-switch max 3; PCM routing is BT-core/DSP-side — no AP-side DAI/AFE writes in BT/SCO paths (§13.4);
mic/speaker gains not in corpora — negative), **OBEX** parser (opcode
`&0x7F`: PUT=2 GET=3 ABORT=0x7F rsp `0x90`; receive to `@BTRecv\`;
CARDAV role UNKNOWN — name only), HID search-target only (UUID
`0x1124` in blob), **PAN/BNEP/DUN/PBAP/MAP/SAP: absent in corpora**.
ILM ids: dest `0xCA`(202), sap `0x9F`(159); power-on msg-id `0x41E6`;
send helper `(0x3F69, 0xCA, 0x9F)`. Timers: `BT_Timer`, `MED base timer`.

### 11.2 Engineer/factory (agent BT-3, H)

- `+EMBT:` channel (handler dec `0x1A1E0`): subcommand byte 1 →
  executor → `+EMBT: %s` response. Executor = `bt_*` dispatcher
  (dec `0x5756` power_on / `0x57AC` power_off / `0x57E6` search /
  `0x582C` bond): state-query shortcut if already in desired state,
  else ILM alloc (power: module pair 202/159; search: size 12,
  fields `[+4]=-1,[+8]=10,[+9]=10`; bond: size 76, addr at msg+4).
- **Bond hex parse**: 12 hex chars from offset 7, converted in place,
  packed **reversed** (first pair → highest byte) — in-memory
  BD_ADDR byte0 = last hex pair. Reproduce exactly for `bt_bond`.
- Factory search test (dec `0x17BC14`): ≤6 attempts, countdown
  sprintf `Wait for searching BT device......%d`, PASS iff ≥1 found
  (`%d  BT devices found.PASS!` else `No device found.FAILED!`).

## 12. GSM stack (complete — OsmocomBB-referenced; sec-main internals blocked, see §12.1)

Prereq: ALICE sec-main decode (§8) — blocked only on the RAM preset-dict HW dump (0x17F8E0 B @0xF00E8BEC);
the L2/L3 (RR/MM/CC/SMS/GAS) wave can proceed on ALICE_2+primary alone
if chunk1 stalls (tasks/queues + `MSG_ID_GAS_*` are already visible there).
Reference:
OsmocomBB @ `/tmp/opencode/osmocom-bb` (layer23 + libosmocore gsm48).
Plan in §9.7. This section is filled last, task-by-task (L1/DSP, RR/MM/
CC/SS/SMS/GAS, SIM, GPRS) mapped against OsmocomBB protocol structures.

### 12.1 L1 / DSP load path + SIM/USIM (gsm1, V)

- **No DSP binary exists in any plaintext corpus.** Primary+ALICE_2
  are one co-resident ARM program (208 validated primary→ROM2 calls;
  stage-2 `0x1000B800` → ROM2 dec `0x2A0–0x3B8`; alice wrappers
  `0x10019DC4` sole caller `0x100146F2` / `0x10019DD8` descriptor-only).
  The alleged reset `blx 0x1024C948` has **no direct reference**
  (dec `0x148` is ROM2's DCMG loader) — agent-5's note corrected.
- **L1 execution evidence points to sec-main RAM** (`0xF02684CC`):
  L1SM handler `0xF02F3CBA` (sec-main CIRQ-0 tail: status latch @`0x8302050C`, no DPRAM reads — §13.7); DCMG-C
  helpers BL into `0xF02xxxxx`. ARM side only programs modem MMIO +
  DPRAM mailboxes: TDMA counter/delay (`0x1003A410` on
  `[0x83020000]`), `0x83070004` 8-byte entry arrays, BSI/BPI init
  loops, `0x8301xxxx`+TOPSM identical timer init, AFE getters/setters
  (`0x82CE0000` stock), MD2G/MDCONFIG clock gates, 14-entry DPRAM
  bank table @`0x100BAF14` (`0x82100000–0x82260000`), speech handshake
  @`0x82207Cxx`. Full ordered sequences in gsm1 report.
- **SIM/USIM:** only the DCL stub is plaintext — DCMG-C (`chunk64`)
  device-init stores `0xA00F0000`/`0xA0100000` into 84 B structs
  (ids 0/1, codes 13/0x21), 47-entry table under `SIM_DCL`; protocol
  helpers are external BLs into sec-main. **No SIM clockgate writes**
  anywhere (13 CTL1 sites decoded: USB/I2C/UART/SEJ only); VSIM1/2
  LDO bases identified, no enabler caller found. ATR/EF/APDU code
  absent; **COMP128 tables + AES S-box proven absent** (A3/A8 on-card,
  cf. OsmocomBB `comp128.h`). ALICE_2: `+ESIMS` reporting,
  `dual_sim_uart_setting` RFC logic, `SIM_BASE_TIMER1` (ids 21/22).
  Implementers: SIM driver proper is sec-main — HW-probe ATR after
  the preset-dict dump (§8).

### 12.2 L2/L3 — RR/MM/CC/SS/SMS/GAS vs OsmocomBB layer23 (gsm2, V)

- **Created-task inventory** (`0x10064430` table, §3.1): GSM voice/SMS
  path **created** — `L1, L1_2, RR, MM, CC, CISS, SMS, SIM, SIM_2, L4,
  RATCM` (handlers in sec-main; unreachable until preset-dict dump).
  **Not created** (NULL entry): `LLC, SNDCP, SM, DATA, RATDM,
  EXT_MODEM, ABM, MBBMSDRV/2, MMS, NMS, SNS, TCPIP, SOC, WAP, PPP…` —
  so the GPRS **data plane is configured but not instantiated** in
  this build (RAC capability bits still built: `MS GPRS = %d,
  multislot =%d, ext dyn = %d` bit-packer @ALICE_2 dec `0x1ABE4`).
- **LAPDm: not found in any readable corpus** (`LAPD*` = 0 in primary,
  ALICE_2, chunks 62–66, **and decoded sec-main** — agent-13 §6.1 found
  no L1/L2/L3 FSM markers there either). Still **U** (handler bodies
  unlocated; sec-main code is OS/media/MMI). **Superseded by §13.7:
  LAPDm located in sec-main (unnamed).** OsmocomBB ref: libosmocore
  `lapdm.h` (SAPI0/3) + `lapdm.c`.
- **GAS = Generic AT/UART byte transport for L4C/ATCI** (no GAS task
  in the 108-record table): `src_id` routing between physical UARTs
  and dual-SIM ATCI instances (`MOD_ATCI`/`MOD_ATCI1`, owner
  arbitration @dec `0xDD920`, `dual_sim_uart_setting`), plus BT
  engineer-AT (`+EBTAT:`). Only literal MSG_IDs in all corpora:
  `MSG_ID_GAS_DATA_IND/REQ` (dec `0x3928/0x3964`); ILM header
  `{+0:202, +2:202, +4:159, +6:msg_id}`; numeric candidates
  `0x54D` (GAS REQ), `0x3F69` (BT bond), `0x3EE1`, `0x41E6`.
  All other RR/MM/CC/SMS msg-IDs are **U (sec-main)**.
- **Task→OsmocomBB map** (S/I): RR→`gsm48_rr.c`, MM→`gsm48_mm.c`
  (timers T3210s), CC→`gsm48_cc.c`+`transaction.c`, CISS→`gsm480_ss.c`,
  SMS→`gsm411_sms.c` (+SMSAL module), SIM→SIM driver+`comp128.h`,
  L4→MNCC/ATCI combined, GAS→L1CTL-SAP-like transport (I),
  RATCM→no OsmocomBB equivalent (U). **Timers** (all via
  `kal_create_timer` @`0x10033B68`, IDs: SIM 21/22, L4C 25/26,
  RAC 32/33, CC 15+inst, MM 13+inst, RRM 43+ret; BT 202, FMR 75,
  GDD 161): `cc_base_timer, CISS_BASE_TIMER, MM_ACCURATE/INACCURATE_TIMER,
  RAC_Base_Timer×2, SIM_BASE_TIMER1, SMS_BASE_TIMER, SMSAL_BASE_TIMER,
  RRM_BASE_TIMER` (init VAs + ID formulas verbatim in GSM-2 §4).
- **L3 FSM internals:** handler bodies now located (§13.7: ALICE_2
  loops/dispatchers + sec-main RR FSM tables + SIM chain); full FSM
  transcription remains future work. ALICE_2 has zero IMSI/TMSI/PLMN/
  handover/TPDU vocabulary (V-negative).
  MMI surfaces reachable: phonebook (`mmi_phonebook_*`), UCM headset
  keys, SMS `@SMSSimCust` FS (structure only, agent-5).

### 12.3 GPRS / TCPIP / AT + engineer surface (gsm3, with correction)

> **Correction (main-agent verified):** GSM-3's task-table reading is
> shifted by 8 bytes vs GSM-2's. Decisive tests: header @`0x10064418`
> is a clean 24 B `{1,108,205,hash64,0x44}` with records from
> `0x10064430` (GSM-2 layout `{name,queue,depth,stack,entry,flags}`);
> DRVBMT's registration stub (dec `0xEDC`, GSM-2 entry `0x1024D6DD`)
> pools to struct @`0x10065750` whose word0 `0x10012C21` points into
> primary BMT code — GSM-3's `0xF0F0F0F0`-means-created argument
> (based on NVRAM/USB/DRVKBD) collapses under the correct alignment:
> those three have real entries (stub/sec-main). **§12.2's created-set
> (41 created; LLC/SNDCP/TCPIP/WAP/PPP… NOT created) stands.**
> GSM-3's alignment-independent findings below are unaffected.

- **GPRS protocol code absent from decoded corpora** (`RLC/SNDCP/LLC/
  PDP/NSAPI/TBF/BSSGP/GGSN/APN/EGPRS` strings = 0; PDP byte-hits are
  Thumb `pDp` code). Only GPRS code site: MS Radio Access Capability
  trace dump @dec `0x1AD3C` (`RL/GEA/SM/PFC` + `MS GPRS/multislot/
  ext dyn` field map — struct bytes/offsets in gsm3 §1.2) + `MDGPRS`
  descriptor @primary `0x1001C320`. Device advertises GPRS-only
  (GMSK) until sec-main proves EGPRS. PDP flow: LOW reconstruction.
- **Data tasks not created** (correct alignment, §12.2): PPP primary
  trampoline `0x1000F969` belongs to **IDLR**, not PPP. OPERA_CORE
  record (64 KiB stack under GSM-3 alignment; under correct alignment
  stack is the same field value attributed to predecessor) — Opera
  code/strings absent in decoded corpora either way (chunk1-blocked).
  GADGET/MTP: no MTP USB interface string; stock USB = CDC+MSC (§4.2).
- **AT surface (132 candidates, 119 ADR-confirmed):** request-side
  `AT+EKEY` test dispatcher (msgid `0xC9`, `l4cstate`/`nitz`),
  `AT+CKPD=200`/`AT+VG` @`0x404B4`, `AT+CHLD=0`/`ATA`/`ATH`
  generators, `AT+CMG…`/`AT+CNMA` SMS dispatch @`0xA2442`.
  Engineer: `+EMBT:`/`+EBTAT:` (BT §11), `+MMI_STR:` handler
  @`0x47ACC`, factory cluster (`+ECHIP:MT6261M`, `+EMFM`, `+EKPT`,
  `+EMOD:CAPTAINK3`, `+MSDC`, `+EMVI`, `+EMAUDIO`, `+ECMFP`,
  `SIM1/2 STATUS`, `BKL/LCM/LED AT OK`). Fast META decoded in EXT
  (`0x10002CB4`, SRAM flag `0x12090` wait loop) + FactoryBin combine.
- **USB data:** composite CDC-ACM+MSC only; **no RNDIS/ECM/NCM**
  (0 hits); AT-over-CDC unproven (LOW — needs HW descriptor capture
  + chunk1). OsmocomBB mapping: MNCC socket ≈ MTK textual URCs
  (semantics map, framing doesn't); SAP-over-BT is a *different*
  protocol from MTK GAS AT transport (gsm3 §3.6).

## 13. Leftover-wave results (13–18, filling in as reports land)

### 13.1 Sec-main preset-dictionary reconstruction (13_secmain_dict) — DECODED, NO HW NEEDED

**Verdict: sec-main decodes in full statically [H].** Agent-6 inverted
the two LZMA window segments: the preset dict is **not** the RAM at
`0xF00E8BEC`; it is the 0x17F8E0-byte region at **VA `0x1024C800`**
(ctx24 scratch_base in `0x10046BF0`), whose contents at `F_ca` time
are the **ALICE_2 hardware-decompressed output** (untranslated u16
stream, 1,571,040 B = `alice2_decomp.bin` — already in hand), produced
earlier in MAUI reset by the ALICE HW engine @`0xA0520000`. Proof in
disasm (`0x10062070` segment select: src_abs < scratch_size → base
ctx24 `0x1024C800`, else ctx20 `0xF00E8BEC`).
Deliverable `re_work/secmain/secmain.bin` (1,470,428 B = `0x166FDC`,
sha256 `9d303042…`) is the **MTK decoder's own output** (Unicorn emu
of `0x1000F0A4→0x10046BF0→0x1006145C`, no hooks). A liblzma decode
with same dict reaches full size but differs in 129,392 code bytes
(MTK quirks; first liblzma branch is an invalid BLX) — **MTK output
is HW-truth**; resources/strings identical except ~1,027 B.
Boot RAM construction (BL1 scatter `0x7000769C/D0`, EXT scatter
`0x10007548/0x10007490`, MAUI early copies) fills **neither** scratch
nor dest — scratch content is purely ALICE_2 HW output (§3.2 boot
order). HW dump (v1) captured the *other* segment (pre-fill zeros,
§14.1) and is superseded.

**Inventory** (dest-rel; VA = `0xF02684CC+off`; strings in
`secmain/strings.txt`, 11,651 lines):
- Code `0x000000–0x0FFFFF` (~1 MiB): ASM/OS core, media/audio
  (`apm_comp.c`, `MedAdapt.c`, mp3/aac/amr/wav parsers, PCM
  route/sink, i2s, sbc, dtmf, `sp_drv.c`), video decode/encode +
  renderer, BT SCO app/drv (`bt_sco_app.c`, `bt_sco_drv.c`), melody,
  font engine (`pixcomfontengine.c`), WGUI inline-edit/search,
  Notification, anti-theft (`*TRACK* MOD:%s IMEI1:%s…` — boundary),
  SIM driver strings (`[SIM_DRV]:SIM%d ATR=`, `SIMEVT/SIMEVT2`).
- **No MSG_ID strings in sec-main (0 hits)**; no L1/L2/L3 FSM code
  identified — sec-main code is OS/media/MMI-services. GSM protocol
  mass remains in primary + ALICE_2 (reports 10–12) [H markers].
- Resources `0x100000–0x12CFFF`: UTF-16 keypad charset tables,
  **GIF89a 128×160 wallpaper** @`0x10ED90` (Photoshop XMP),
  **JPEG 128×160** @`0x111E2C` (gd-jpeg, quality 90),
  `+CSCS: ("IRA","GSM","HEX","PCCP437","8859-1","UCS2",…)`,
  **WAV PCM tone** @`0x129E30` (mono 22050 Hz 8-bit, RIFF 0x556).
- Indic shaping `0x12E000–0x15FFFF` (~200 KiB): UTF-16 script blocks
  (Devanagari/Bengali U+0900, Gurmukhi/Gujarati U+0A00, Oriya/Tamil
  U+0B00, Telugu/Kannada U+0C00, Malayalam U+0D00) interleaved with
  `0xEAxx` private-use glyph IDs + pointer pages — **font/shaping
  tables, not language packs** (15 language names from primary
  chunk60 occur nowhere in sec-main; only `English`/`Chinese` in tail).
**Window-model correction (agent-13 addendum, H):** agent-6 inverted
the two LZMA window segments. Segment select in decoder `0x1006207C`
(`ldrhi→ctx24 / ldrls→ctx20`): logical positions `<0x17F8E0` read
**ctx24 scratch `0x1024C800`**; output positions read/write ctx20
(`0xF00E8BEC+pos` = dest onward). The history segment at
`0xF00E8BEC` is **never read for dict bytes** (segment-swap Unicorn
tests: dict-in-scratch/history=anything → full decode; dict-in-
history/scratch=zero → 361 B fail). Scatter passes
(`0x10060138`/`0x10060250`, verbatim segment tables in agent-13 §9.3)
actually **zero** the history span (memsets ending exactly at dest).
Dict fill is the **ALICE HW engine** (`0xA0520000` FIFO, via reset
`0x1000A7CC blx 0x10019DD8` → builder `0x1001B44C` mode 102 →
engine `0x1001D3C4` → scratch, poll `+52`, then `BLX 0x1024C948`
@`0x1000A7E4`). Dict file `secmain/dict_alice2_hw_untrans.bin` is
byte-identical to `alice2_decomp_translated.bin` (sha256
`f236ca9051…`) — HW output *is* the branch-translated stream.
HW v1 capture analysed: only {0x00,0x20} periodic bus pattern
(uninitialised PSRAM pre-EMI-init), 7.56% equal to dict by coincidence;
after scatter zeroes applied it is all-zero. No CPU fill to replicate.
- Tail `0x160000–0x166FDC`: pointer tables, T9-like syllable tables,
  charset/MIME strings, **engineer AT list** (`AT^MSDC, AT+ELED,
  AT+EMOD, AT+ELEDG, AT+EMVI, AT+EMBKL, AT+ELCM, AT+EMFM, AT%CUSTOM,
  AT+EMAUDIO, AT+ECMFP, AT+ECHIP, AT+ESIMS, AT+ELEDT, AT+EKPT,
  AT+ERST, AT+EFRST`), MM cause strings, operator tables
  (`40420, 410…`, `ADAM, CELCOM, M1-GSM…`), NVRAM paths, feature
  names (`camera/gfxold/launch/resmgr`). No DSP blob markers.

### 13.2 Island A format (14_island_a) — CRACKED

15 chunks `0x67074–0x7C507`: 13 raw LZMA1 (props `0x5C`, dict 4 MiB,
no stored header — synthesized by wrapper `0x10045428` from pool
@`0x45478`) + 2 stored (C02/C03). 24 B trailers
`{A,0,unpacked_B,self_VA,start_VA,packed_len}` (12 B for stored).
Loader: selectors `sel1 0x10030780`/`sel2 0x100307F8` → helper
`0x100465CC` → LZMA wrapper, called from `0x1005B8A0`; selector map
(5,7,24,25,30,6001–6003) pairs type-4 + type-3 chunks (+type-6 only
for selector 5). Post-decode expansion (no ALICE layer): type-4
BE-u24→LE-u32 @`0x82040000+(A<<2)`, type-3/6 BE-u16→LE-u16
@`0x82130000/0x82260000+(A<<1)`. Contents: font/resource tables
(smooth ±32767 curves, shared prefixes C11/C12/C13) — glyph
semantics L pending ROM2 consumer. Outputs:
`/tmp/opencode/re_work/island_a/` (packed/out/expanded + manifest).
End corrected: trailer15 ends `0x7C507`, plain table from `0x7C508`.

### 13.3 ALICE₂ leftovers: camera slave/G2D/DMA/ISINK/headset/GDI (15_alice2_leftovers) — SOLVED

- **Camera SCCB (V):** register fn `0x102BE138` (both PowerOns,
  args `r0=0,r1=0x80,r2=1,r3=1,arg5=0x64`): element @`0xF014AFCC+4+dev*12`
  = speed word `0x64`@+4 (agent-3's "+4 slave" was this), addr/data
  widths **1/1** @+6/+7, **slave byte `0x80`** @+8 (write `0x80` /
  read `0x81`, 7-bit `0x40`). CAM block: `[0xA0420000] |= 1<<29`
  in both PowerOns. **GC6153 ID = `0x6153`** (regs F0:F1, pool
  `0x102B2D30`); GC6133 ID `0xBA` (reg F0). CMMCLK: **no divider/
  frequency setup exists** in either corpus (negative) — leave HW default.
- **G2D base `0xA0440000`** (pools @`0x10012EC8`): reset pulse
  `strh 0,2,0,[+8]`, IRQ28 handler `0x10013D60`, status `+0xC` bit15,
  kick `[+0x10]=1`, `[+4]=1`, `strh 0/1,[+0]`; src block `0xA0440140`,
  dst block `0xA0440040`; full blit sequence + opcode/format maps in
  agent-C §2b. **IMGDEC: no MMIO block** (mutex/event names only).
  `IDP_RESZ_CRZ` = RESIZER @`0xA0410000` (handler `0x10014E86`).
- **DMA (`0xA0070000`, stride 0x100):** start helper `0x10039DA4`
  layout `{+0/+4/+8/+0xC addrs, +0x10 len, +0x14 ctrl, +0x18 start
  (1<<15), +0x1C status, +0x20 ack, +0x2C alt}`. MSDC channel =
  ctx+0x3C byte, USB = EPctx+0x38/+0x3C — **values in RAM `.data`
  templates, not found in code (HW probe)**. LCD uses internal ROI
  DMA (no A007 channel); SFI/audio have no generic-DMA callers.
- **ISINK curve SOLVED (V, corrects agent-3):** exact-match table
  `{4,8,12,16,20,24,32,40,48} → index {0..8}` @BL `0x1000843C` /
  MAUI `0x10066A84`; `>24 → key>>1` transform in dispatcher
  `0x10003F68` via lookup `0x10005868`.
- **Headset/ACCDET (V):** DCL51 path @`0x1000DE0A` polls ADIE
  `0xA0750000+0x3C` bit31 (Ack/Enable 51 @`0x1000DE34`), no threshold
  immediates; ALICE_2 headset handler passes `r0=5` to an unresolved
  veneer — consistent with DZ09 ch5=ACCDET, **not proven**; thresholds U.
- **GDI FB (V/U):** flip `0x1001ABDC` reads `*(0xF009627C+0x20)`
  (single deref — agent-3's double-deref was a shell artifact),
  w/h hard-coded 128/160; layer creation `0x1001C4F8` sets
  `desc+4=0xF009627C`. No direct write to `+0x20` found in searched
  regions; no ping-pong in primary — single-vs-double remains U.

### 13.4 BT leftovers: ME dispatch, script parms, SCO PCM (16_bt_leftovers) — RESOLVED

- **ME dispatch:** ROM pair tables in primary @`0x100BD458` (13
  {builder,checker} pairs) + `0x100BD4C8` (11 pairs, FCC4 variant),
  walked by alice Fn@+0x7EC78 via RAM copy @`0xF0058448`
  (cursor `[q+0x34]+=8`; checker: 0=advance, `0x13`=repeat builder,
  2=wait). Transport-start Fn@+0x7ED18 sets cursor, tail-calls
  builder #0. Walker wrapper Fn@+0x71D42 registered in primary
  handler list @`0xBF6E8` beside init/power twins (the three
  no-BL-caller entries). Style-B: per-command wrappers
  @alice+0x68300–0x688xx switch on event {1,3,4} and BL builders
  (prior "no callers" was a BL-decoder artifact — corrected).
  Vtable built by Fn@+0x64208 (16-u32 copy from chunk1 ops table
  into `[*plat+0x18]`; fields +0x10/+0x34 unused in alice).
- **Script filler:** init Fn@+0x66750 reads **NVRAM LID 79
  (`MP33_004`), record 1, 47 bytes → q+4** via veneer `0x10037C40`
  (record verbatim @primary `0xC1B10`; file absent from FS image →
  chunk1 defaults). Fn@`0x103054D8` patches payload[0..5]
  (platform ID + tick word), sets `[ctx+0x40]/[0x44]`, writes back
  via `0x10037C30`.
- **Read Local Version `0x1002` / BD_ADDR `0x1009`: builders proven
  absent** in both corpora (pool + XOR-immediate censuses); only a
  `0x1009` completion compare exists. Sender must be chunk1.
- **SCO PCM: negative, premise corrected.** `0xA0440000` is the 2D
  graphics block (fernly), not audio; DAI pins are not muxed to DAI
  modes in the stock table. No DAI/PCM/AFE writes exist in any
  BT/SCO path — SCO enqueue goes via veneer to chunk1; PCM routing
  is BT-core/DSP-side.
- **Power-core:** init stores `0x102BE54D` into `[ctx+0x70]`,
  registers `ctx+0x64` via vtable+0x14; powercore overwrites with
  Fn@+0x7ED18, timeout 1000. TOPSM `0xA0180804 |= 0x44` bits 2+6 =
  OR-only enables (unnamed anywhere); USCNT polls are 141/29 raw
  ticks after ×0x455>>10 scaling, guard `0xFFFF` equal-reads.

### 13.5 Misc: FTL 'M' sector, WAV table, LID semantics, GPIO52/53 (17_misc_leftovers)

- **FTL logical 0 = MBR** (see §7): partition `{boot=0x80, type=0x01
  FAT12, LBA=1, count=474}` + `55AA`; types are NOR bit-clearing
  commit stages `FF→FD→7D/BD→3D→39`; seq = u16 global counter; GC
  trips when mount counters exceed 1. Reader/writer recipe in
  agent-E §1 (mount `0x10021B20`, repair `0x10021E50`).
- **WAV @0xBD768: dead template** — zero xrefs (absolute/ADR/window)
  in primary/EXT/ALICE_2; following bytes are other tables, not PCM.
- **LID semantics (S):** record `{…, id@+20, recsize@+24, handler@+28}`
  — MP0C (1100×40 B) phonebook-shaped, MP0H (24×2000 B) message-class,
  MP1K/MP1J paired SIM stores (contents redacted); PACKALID/INFOALID
  have no LID record (manager bookkeeping). **BT LID negative confirmed**
  by code-xref check — BT persistence is FS-only (`@BT\DEVDB`/`COD`).
- **GPIO52/53 unused** (zero consumers both corpora). Pin-byte[13]
  GPIO26 CMPDN used only by ALICE_2 camera PD pulse @`0x10316814`;
  [14]/[15] GPIO43/44 only by ALICE_2 SW-I²C init
  @`0x102BE114→0x102CAF7C` (software I²C for camera SCCB — complement
  to the HW controller in §4.2).
- **GC9106 ID `0x9108` reliable** (clean dword pool @`0x10029710`,
  `cmp` @`0x100296A8`; ST `0x89F0` @`0x100297EC`).
- **ABIST = PMU analog BIST**: sole caller PMU test aggregator
  `0x100203B8` via DCL dispatcher `0x1003CAE0`; short form probes
  ABIST_CON3 bit3, long form brackets with TEST_CON0 bit5, ≤5×50 µs
  polls. Not charger-WDT, not RTC (see §4.3 correction).

### 13.6 Music playback end-to-end (18_music_playback)

**Chain:** file → `aud_player_media` object (alloc 0x84, type 8, vtbl
dec `0xC8D10`) → dispatcher dec `0x43178` (cmds 6/7/8/0x14/0x15/0x16,
component @ctx+0x28) → format-open dec `0x5653C` (fmt byte
`[ctx+0x6E]`: 30→AAC, 7/8→DAF, 13/16→DAF) → parser/decode component →
MED / `AUDIO Q` → DSP DPRAM helpers (`0x10044EC4`→`0x82200000`,
`0x10044F0C`→`0x82100000`, byte-swapped) → speaker/earpiece/BT/FM-out.

- **Parsers (verbatim):** DAF sample-rate whitelist
  8/11.025/12/16/22.05/24/32/44.1/48 kHz iff ch∈{1,2}; AAC ADTS sync
  `(b&0xF6)==0xF0`, len `((b3&3)<<11)|(b4<<3)|(b5>>5)`; AMR frame walk
  `FT=byte>>3`, `len=(tbl[FT]+7)>>3`, `#!AMR` check; WAV ops table
  @dec `0x80F68` (RIFF/WAVE/fmt/data + 7 fn ptrs, ch@+0x76/bits@+0x74);
  MMA object alloc 0x50 type 6, 10-entry vtable. Extension registry
  has **no audio extensions** — playable list is parser-proven;
  `.ogg` suffix-check only, `.m3d` registry-only.
- **AFE/ABB reality check (corrects earlier assumption):** stock ARM
  **never writes AUDIODL** (`0xA0720000` = 0 hits); `0xA0730000` in
  stock is ANA clock config (+0xC/+0x10/+0x14/+0x20), **not proven
  ABBA**. Only direct ALICE AFE write: ata test `[0x82CD0000+0xC] &= ~0x200`.
  AFE base discrepancy: **both `0x82CD0000` and `0x82CE0000` appear in
  stock** — HW probe required to settle. Primary AFE clock fn verbatim
  in report §4.1 (mode table in RAM). PMU SPK: EN-first speaker-on,
  `CON3=0x4800` init, generic setter `0x10036C14`; **no UI→gain mapping
  in corpora**. DZ09 AFE sequences are reference-only (labelled).
- **Ringtone/MIDI/iMelody:** chunk66 (DCMG-E) contains a **full SMF
  MIDI parser** (RIFF skip 20 → `MThd`, fmt≤2, tracks 1–64) + iMelody
  parser (keyword/effect/sine tables); dispatch 0=MIDI, 3/1=iMelody.
  Keytone: negative (no DAC-test writes in stock — our PMU beep is
  custom-FW-only behaviour, already HW-verified as audible).
- **FM audio:** FSPI power seq @dec `0xEE5A4/0xEE614` (delays 23/4);
  audio-route veneer identities unknown; **RDS negative**.
- **A2DP:** re-verified (ctx/mutex/caps-callback/0x4000 type-6 alloc);
  SBC encoder + caps are peer/DSP-side — no static caps/rates in corpora.
- **Recording:** `aud_record_mutex`, states `0x21→0x22`, buffers
  0x3000/0x4000, AMR magics, dest `<drv>:\Call Recordings\` →
  fallback `<drv>:\Audio\`, playlist `@Playlists\audio_play_list.sal`.

## 14. What remains — and the HW RAM dump that unblocks the biggest piece

Status after waves 1–12 (boot/power/LCD/sensors/USB/FS/ALICE/BT/GSM) and
the leftover wave (§13, reports 13–18 filling in). Three categories:

### 14.0 Still unknown, by cause

**A. Blocked on the sec-main preset dictionary** (one HW dump unblocks):
GSM L1 DSP code + load details beyond the MMIO sequences already
extracted, LAPDm code, all L3 FSM internals + RR/MM/CC/SMS msg-IDs
(only the 2 GAS strings are literal), SIM/USIM protocol (ATR/EF/APDU),
remaining 15 language packs (Assamese…Bodo), MMI screens/menu trees,
BT ME dispatch + script-parm filler *iff* they live in sec-main,
music DSP internals *iff* they live in sec-main. (Island A is **resolved** —
raw-LZMA chunks, §13.2 — and is not behind this blocker.) Pointers into
sec-main are proven (task entries, handler pools); bytes are not
readable until decoded (§14.1). Follow-up RE after decode is queued
in §9.7/§12.

**B. Hardware-only unknowns** (firmware-invisible runtime values;
probes in §9.5): camera PCB population + SCCB slave address (RAM
struct), SD CMD0 timeout cause, headset AUXADC channel/thresholds,
vibrator presence/control pin, BT script-table parm bytes (runtime
NVRAM queue buffer), ISINK level→step curve if runtime-built,
GC6153 ID compare value (code-side L), per-unit panel variant.

**C. Not in `dump.bin` at all** (cannot be RE'd from these files):
BL1/EXT signing key (SHA-1 trailers verify; re-signing needs the MTK
key — hence only the unsigned slot is patchable); IMEI / RF
calibration / BD_ADDR / link-key *values* (redacted by design —
structure only in §7/§11); NVRAM user-data values; DSP instruction-level
detail beyond what sec-main disassembly + MMIO evidence gives.

### 14.1 HW RAM dump procedure (preset-dict capture)

Kit (in-tree): `firmware/dump_main.c` + `make build/fw_dump_gfh.bin`
(payload 0xD1C) and host `firmware/tools/psram_capture.py`.

**Why flash-booted, not RAM-booted:** the history buffer
(`0xF00E8BEC`, 0x17F8E0 B) is filled by EXT_BOOTLOADER's scatter-load
*before* jumping to the MAUI entry at `0x1000A5B0`. A payload flashed
into the normal unsigned slot (0xA000) therefore starts with the
history intact and pristine (MAUI's `F_ca` decompression never runs).
A simple_da RAM boot skips EXT entirely — the history would not exist.
The dumper reads via the `0xF0000000` PSRAM mirror VA, so it never
touches `EMI_REMAP` (avoids the bank-0 write wedge, §8).

Steps:
1. Build: `make -C firmware build/fw_dump_gfh.bin`
2. Flash it to `0x00A000` like normal custom FW
   (`docs/BUILD_AND_FLASH.md` §5, lava_flasher `[5]`). This overwrites
   only the custom slot; signed regions and FTL/NVRAM are untouched.
3. Keep USB plugged in and power on (dumper does the battery latch +
   USB init itself; screen stays dark — no LCD init by design).
4. Capture: `python3 firmware/tools/psram_capture.py`
   - waits for enumeration (`0E8D:0003`), reads `HISTREADY` line
     (prints `remap=`/`bbpu=` sanity: expect remap `0003` or `0000`
     with mirror reads still valid, bbpu bit2 set),
   - sends sync byte `G`, receives exactly `0x17F8E0` history bytes,
     verifies the device FNV-1a against its own, reads the 256 B
     scratch peek @`0x1024C800`,
   - saves `firmware/build/psram_history.bin` (sha256 printed),
   - auto-verifies: liblzma raw decode (lc2/lp0/pb2, dict 4 MiB,
     preset = captured history) of sec-main stream
     `dump.bin[0xC344D:0x16CC1E]` → expect `0x166FDC` bytes written to
     `firmware/build/secmain.bin`.
5. Restore normal FW: reflash `fw_flash_gfh.bin`.
6. Hand `secmain.bin` back for the GSM-L1/L3 + languages follow-up (§12).

Troubleshooting: no `HISTREADY` → check `lsusb` shows `0e8d:0003` and
the device actually booted the dumper (dark screen is normal);
FNV mismatch → re-run capture (bulk USB should be lossless);
decode short/error → wrong region captured (check `remap=` in
HISTREADY; mirror reads are remap-independent, so a short decode
means the scatter-load layout differs from agent-6's model — then
agent A's static reconstruction (§13.1) is the fallback).
**Update (resolved):** agent-13 proved the history segment is never
read (segment-select inversion, §13.1) and decoded sec-main fully
statically — dict = ALICE_2 HW output @`0x1024C800`, fill by the HW
engine (`0xA0520000`) during the reset alice wrapper. The v1 HW
capture (pre-fill bus pattern) is therefore superseded; a v2
confirmation dump would break after the alice wrapper returns
(~`0x1000A7E4`) and read `0x1024C800` len `0x17F8E0` (expected sha256
`f236ca9051…`, identical to `alice2_decomp_translated.bin`) plus dest
after `F_ca` (expected `9d303042…`) — full spec in agent-13 §9.5.
No CPU fill function needs replicating.

**Timing correction (HW capture v1, 2026-12-08):** the v1 dumper reads
at MAUI entry and captured `psram_history.bin` (sha256 `ad2220f3…`,
FNV `B980AB45` OK on-device) is **75% zeros, only bytes {0x00,0x20}** —
the history buffer is filled *after* entry during MAUI early init
(before `F_ca`), not by EXT scatter. All placements of this capture
decode only 361 B (identical to zero-dict). Agent A is locating the
fill site (memcpy into `0xF00E8BEC` in early init); v2 dumper must
run *after* that copy (call/replicate it, then dump). The scratch
peek @`0x1024C800` also hangs the block (device-side) — non-fatal,
history saves first. Static reconstruction from the fill source may
make a v2 HW dump unnecessary.

### 13.7 Sec-main GSM handler bodies (19_secmain_gsm_handlers) — LOCATED

**Premise correction (V):** stub-pool values (`0xF036xxxx`) are **20-byte
descriptor structs in sec-main data** `{word0=main loop, word1=init fn,
0, 0/word3, 0}`, not code. ALICE_2 stubs and the sec-main direct cluster
are the identical 12-byte descriptor-address stub. Following word0/word1:

- **ALICE_2 bodies:** CC/CISS/MM/RATCM/SMS/SIM-dispatcher/L4 main loops
  (shared generic KAL recv loop: recv → tag dest-mod → dispatcher(ilm) →
  free unless `ilm+0==0x67` ownership sentinel) + dispatchers:
  CC filter {0x343,0x342,0x33F,0x344,0x32A,0x3CFA,0x1BEB},
  MM 0x2BF–0x2EE, CISS 0x389–0x392, RATCM 0x1D98–0x1DE0,
  SMS 0x3EE–0x405 — with deep FSM clusters via the byte-table switch
  helper (SRAM `0x70008BAC`, never-returning BLX + inline tables).
- **Sec-main bodies:** RR loop (dispatch by dest-mod−43 → ctx-setter
  `0xF0304ED4` + FSM `0xF026B600` with four msg×state tables at
  S+0x11FF58/0x120358/0x120758/0x120DB8, state `byte[ctx+0x1D]`),
  RSVA (two-level table tail-call `0xF026AEAC`), USB (inline), FT,
  L1/L1_2 loops (msg thresholds 0x1363/0x3D11/0x1739…).
- **ILM layout (confirmed in bodies):** `+0 u16 src?, +2 u16 dest-mod,
  +4 u16 ?, +6 u16 msg_id, +8 ptr local-para, +12 ptr peer-para`.
  Sec-main loops call the same KAL primitives via ARM veneers.
  GSM-2 §5 numeric candidates (0x54D/0x3F69/0x3EE1/0x41E6) do **not**
  appear in GSM dispatchers (BT/GAS only); timer IDs explained by
  dest-mod allocation (MM 13/14, CISS 0x11/12, SIM 21/22…).
- **L1SM** `0xF02F3CBA`: CIRQ-0 ISR tail — reads status
  `u16[0x8302050C]`, latches to ctx+0x3C, bit-decodes → `0xF02B9F44`,
  acks `0x8000`/`0x7E0`, TOPSM timestamps. **No DPRAM/mailbox reads**
  (corrects GSM-1 §12.1 speech-handshake note).
- **SIM complete chain:** ALICE_2 dispatcher `0x1025A25C` → case
  veneers → 17 sec-main bodies (S+0x10690…0x14528); clock-gate
  `str 0x10/0x20 → [0xA0010324]` (CTL1 CLR bits 4/5) in `0xF02F53E0`
  — SIM clockgates **do exist** (sec-main; GSM-1's negative was
  scoped to primary/ALICE_2); reset/ATR-receive `0xF028F2E4`; ATR
  print + direct/indirect convention detect `0xF027FEC0`; APDU
  builder `0xF02FDB38` (CLA `0xA0` vs `0x80` by mode) + gate
  `0xF02FE8BA` (error 0xA03); DCMG-C SIM_DCL verified (helper
  `0xF02ADB40`). COMP128/AES tables absent in sec-main too ⇒ A3/A8 on-card.
- **LAPDm: still V-negative in all corpora** (strings/symbols/timers = 0
  incl. sec-main; sole `SABM` hit is BT RFCOMM). Subsumption inside RR
  action bodies remains **U** — the last GSM unknown short of full FSM
  transcription from the RR tables above.
  **CORRECTION (overnight LAPDm hunt): LAPDm IS in sec-main, unnamed.**
  TX formatter `0xF030C86C` (sec+0xA43A0), UI sender `0xF02772D0`,
  SABM/DISC builder `0xF02CA7D0`, 6B-handler entries
  `0xF02D3874/38B0/39BC/3AE4/3B34`, state actions
  `0xF0276CD4–0xF0277218`, dispatch table `0xF0388150`; feature flag
  `L2_rand_fill_bit` at S+0x124 (setter `0xF026EED8`) gates 0x2B-pad
  vs random fill. Wire format (V): addr `(SAPI<<2)|(CR<<1)|1`, len
  octet `(len<<2)|1`, I `(Nr<<5)|(P<<4)|(Ns<<1)`, RR `…|1`, REJ `…|9`,
  SABM `0x3F`, UA `0x63`, DISC `0x43`, DM `0x0F`, UI `0x03`; totals
  21 (SACCH) / 23 (SDCCH/FACCH). RX air-frame parser + T200 delivery
  still U. Custom impl: `services/lapdm.c` (L1 callback seam; L1/DSP
  remains the blocker for air-interface operation). Addendum: send
  helper `0xF0302660` dest mods are `0x2B+sel` / `0x31+sel` where
  selector `0xF0305158` returns 0/1/4 by ctx identity (mods
  43/44/47 and 49/50/53, RR group); table-base pool single hit at
  sec+0xED8CC confirms `0xF0388150`.

### 14.2 HW probe session results (2026-12-08, device in hand)

Run via `/dev/ttyACM0` against probe FW (payload `0x3924`). Raw log:
`/tmp/opencode/probe_results2.txt` (host-side).

- **P0 `i`:** CSTG=4 (superloop, scheduler correctly off), RUN=11,
  TICK advancing, BAT=3977 mV CHG=1, USB FADDR=0x14 CFG=1.
  `usb_debug_dump` printed only USB lines (no LCD_RDID in this build —
  panel variant still unrecorded; both panels are driven by our FW).
- **P1 `scan`:** **0 ACKs** on GPIO43/44 — no I²C devices on that bus.
- **P2 `cam` / `cam2`:** I²C1 (43/44) NACK both times. SCCB bitbang
  (30/27) **ACKs with F0=F1=0x00** both unpowered and after the
  CMPDN-pulse + CAM-bit29 sequence → something pulls SDA low on the
  SCCB pair (camera likely populated but not responding to ID reads
  with the simplified sequence — exact stock PowerOn pin byte
  `*0xF0108830` + CMMCLK mux not replicated). **Presence: probable,
  ID unconfirmed.**
  **Update (cam3/cam4/cam5, full sequence):** with VCAMA LDO on,
  CMPDN pulse, CMRST (GPIO25) pulse, CAM bit29, and CAM pins muxed
  mode1 (MCLK), reads are unchanged: I2C1 NACK; SCCB data pins
  GPIO27 **and** GPIO28 idle **low despite pullups enabled**
  (GPIO30 SCL idles high ✓) and return `00 00` on both data pins.
  Verdict: SCCB data lines are actively held low (module present in
  standby/reset, or footprint pulldowns) — bitbang ID read does not
  complete; stock HW-SCCB path (CAM block / `0x1004903C` HW transfer)
  not replicated in probes. **Presence: probable, ID unconfirmed**;
  a cam6 with the HW I2C controller (`0xA0120000`, agent-3 §8 helper)
  is the remaining test if pursued.
  **Update (cam6–cam9, HW controller `0xA0120000`):** transfer
  `0x1004903C` + divider helper `0x100454A0` re-derived exactly
  (TX presc-1=1/div-1=32 → `+0x20` bits8-10/bits0-5; RX
  presc-1=7/div-1=8 → `+0x48` bits12-14/bits8-10; `+0x18` low=width;
  start=`[+0x24]=1`; tail clears `+0x10` bits4/2). cam8 (`D1/DD`
  by register) had wrong `+0x20`/`+0x48` fields and no control.
  cam9 (exact fields, per-pin-group attempts + wrong-slave `0x82`
  control): **DATA pops are constant `0000 A8 A8` on both pin
  groups (43/44 and 27/28/30) and at the wrong slave** — controller
  FIFO artifact, **not sensor data**; cam8's `D1/DD` are likewise
  artifact-grade. Suspect poll race: `+0x0C` bit15 may still be
  idle-high right after start, so DATA is popped pre-completion.
  **PARKED (user: fix later). Resume plan:** cam10 diagnostic —
  sample `+0x0C` waveform after start to learn busy/done bits,
  then poll clear→set, then re-run ID reads (`BA` / `6153`).
- **P3 `v` baseline + headset in/out (complete):** baseline AUX0/1=`2DB` (VBAT/
  ISENSE track), AUX2=`0C7`, AUX3=`12F`, AUX4=`121`, **AUX5=`000`**,
  AUX7=`025`, AUX8=`024`, AUX6/9–15=`000`. Headset in: AUX5 still `000`,
  AUX7/8 `02C/02B`. Headset out (re-run): **identical to headset-in**
  (AUX7/8 stay `02C/02B` — drift, not detection). ADIE peeks identical
  in/out (`0xA075003C`=0, `0xA0760300`=0, mask `0x3FFF` uninitialized
  under our FW). **Verdict:** no observable headset signal via AUXADC in
  our init state; stock detection is the ADIE ACCDET comparator (DCL51
  path, §13.3) which needs RegisterEINT init our superloop never runs
  — superseded by the GPIO52 update below (`hal/headset.c` polls
  DIN1 bit20).
  AUX5-as-ACCDET remains unproven; implementers should use the ADIE
  EINT path, not AUX polling. Thresholds still U.
  **Update (headset #2, HW-confirmed):** GPIO52 (DIN1 bit20, EINT23
  pin) drops 1→0 on insertion and returns 1 on removal
  (`0x0038F81F` out ↔ `0x0028F81F` in) — **GPIO52 is the 3.5 mm
  jack-detect line**. Headset #1 was not DIN-peeked (AUX/ADIE only,
  no signal there); AUX5 stayed `000` for both headsets.
  Implementers: poll DIN1 bit20 or EINT23 for jack detect.
- **P4 GPIO DIN:** DIN0=`0xC001FC00` (pins 10–20,30,31 high),
  DIN1=`0x0038F81F` (pins 32–36, 43–47, 48–49 high; SIM pins 37–42 low).
- **P5 vibrator: NO vibration felt (user-confirmed, twice).** `vb1`
  sets VIBR_CON0 bit0 (`0C22→0C23`, status bit15 set while on: `8C23`);
  `vb0` clears it. No motor driver strings in *any* corpus incl.
  decoded sec-main (`vibrat`×0; sole `motor` hit = “Motorola HT820”
  device name). **Verdict: no vibrator motor populated on this unit**
  (LDO rail enables electrically). If a board variant has a motor,
  the same VIBR LDO bit0 toggle is the driver (SRCLKENA gating U).
- **P6 SD:** card **detected + initialized** (CMD0–7 OK, OCR
  `C0FF8000`, SDHC, present=1; `SDC_CFG=0x50000200` DTOC+BLKLEN ok).
  Sector read fails at **CMD17 accept**: `SDC_CMDSTA=0`, `SDC_DATSTA=0`,
  `SDC_STA=0x8007` after 300k polls. Next debug: stock CMD17 write
  sequence vs ours (field-by-field), or DMA path (stock uses DMA).
  **Static pass (no HW):** pinmux eliminated as cause — `hal/lcd.c`
  sets MODE(24)/MODE(32)=`0x11111111` at boot (stock table
  `0x10083C14`), so GPIO31–36 were already muxed (explains why
  CMD0–7 worked despite `sd.c` then muxing camera pins 25–27;
  sd.c now aligned to stock 31–36, behavior-neutral). Remaining
  prime hypothesis: **DMA-armed data phase** — stock sets
  `MSDC_CFG` DMAEN bit17 before issuing data commands
  (`0x1000EC0E`, GDMA setup via ctx struct at `0xF0057CA4` family,
  completion polled on `SDC_STA` bit4); our pure-PIO path keeps
  DMAEN=0, and a dtype=1 CMD17 apparently never completes
  (`SDC_CMDSTA` stays 0). Also unverified: our CMD-word
  dtype/blklen encoding (bit11 + bits16+) vs stock's ctx+0x24
  construction in `0x10011D20`. Next HW session: CMD17
  diagnostic printing `SDC_STA/CMDSTA/DATSTA` transitions, then
  DMAEN=1 variant, then full GDMA path if needed.
- **P7 AFE base: `0x82CD0000` wins** — poke `1` sticks at `+0x210`
  there, ignored at `0x82CE0000`. (Both bases appear in stock code;
  `0x82CE0000` references are to a different block / dead configs.)
- **P8 BTIF:** STATUS+0x14=`0x60` (TX-ready idle), CTRL=0 — sane idle.
- **P9 calibration pass (2026-12-08 eve, console v2):** GPT4 rate
  measured 25.7 MHz over 20 s (26041 ticks/ms assumption holds);
  SD clock trial picks divider 32 (sig-verified), sector 0 read back
  byte-exact (MBR `0xAA55`, part type `0x0C`); FM FSPI registers latch
  writes (VAL=0xF sticks) but chip never responds (all reads 0) —
  power/clock prerequisites live in the ALICE_2 FM driver, deferred;
  BTIF TX proven (`btcmd 0C03` rc=0), RX event never arrives even
  with `CTRL=1` — patch-first hypothesis, needs `btpatch` exposure;
  SCCB pins 27/28 have no latchable internal pullup and idle low —
  camera bus unusable without board pulls; audio beep measures
  ~0.5x requested duration (toggle-loop overhead, cosmetic); END-key
  polarity active-high confirmed live; task stack watermarks
  HB20/BAT24/UI77/USB84 free words at current sizes (56/64/224/256).
