# Public SDK source facts (MT6261 / MT2503)

Consolidated findings from public MediaTek SDK drops (MT2503_SDK, wizio-mtk,
DZ09, Logicrom) relevant to this project. Source trees are proprietary -
this file records facts, addresses and short excerpts only, not copies.

## DSP / audio

### DSP firmware module identities (dsp_ram.lib objects)

| Module | DSP start | Decoded len | Our selector |
|---|---|---|---|
| `dll_6261_Header_Kernal` | 0x0400 | 207 | 0xFF (kernel) |
| `dll_6261_Audio_Header` | 0x0460 | 5073 | 0x18 |
| `dll_6261_TCH` | 0x0460 | 20364 | 7 |
| `dll_6261_Audio_DM_REMAP` | 0x0C00 | 255 | - |
| `dll_PM_6261_VSG` | 0x3F00 | 66 | 30 (dispatch B 0x1E) |
| `dll_PM_6261_AECS` | 0x0400 | 3660 | - |
| `dll_6261_TCH_1` | 0x1FA0 | 4818 | - |
| `dll_6261_TCH_2` | 0x1FA0 | 2964 | - |

DDID ids (ddload.h): WAVETABLE=3, AAC=5, EES/AEC/NR=7, AAC_PLUS=8,
AWBDEC=19, MUSICAM=20, SBC=23, AudioHeader=24, I2S=25, IPS=29, VSG=30,
PCM=31, Internal_Header_Kernal=255, SPH_TCH_1..3=6001..6003.

### DSP core

ADSP-21xx-compatible (Analog Devices ADSP-2100 family): 24-bit
instructions, 14-bit address spaces. See docs/HW_PROBES.md P14 for the
full evidence chain and `tools/adsp_dasm.py` for the disassembler.

### DPRAM / SHERIF map (dpram.h, inc_dpram.h)

- SHERIF region: DSP words 0x3A00-0x3F4C (AP = 0x82200000 + 2*word).
- 0x3A00: DSP task status (DSP_STATUS / MCU_STATUS / MTCMOS / ROM version).
- 0x3F06: `DP2_WAV_CTRL_FIELD_BASE` = DSP_PCM_CTRL / W / R (0x3F07/08).
- 0x3F36/37/38: PCM ring data address / length / pagenum.
- 0x3F43/44/45: `DDL_TASK_FLAG` / `DDL_CHECK_POSITION` / `DDL_TASK_ID`.
- 0x82207E7A: `DP_AUDIO_ASP_COMMON_FLAG_1` (bit5 Initialized, bit3
  PCMPLAY_RAMCODE_PATH, bit1 AUDLP_ENABLE, bit0 DSPMEM_NEED_CACHE_INVALID);
  `DP_AUDIO_ASP_COMMON_FLAG_2` bit0 Routine_SD.

### AP-side PcmSink protocol (PcmSink.c, bringupmre/MT2503_SDK)

- Open: `ClearDSPAudioCommonFlag()` -> `DSP_DynamicDownload(DDID_AudioHeader)`
  -> `pcmsink_Audio_Dsp_Init()` -> `AM_AudioPlaybackOn(...)`.
- Start: `*DSP_PCM_CTRL = WAV_DSP_STATE_INIT`; poll for `WAV_DSP_STATE_RUNING`;
  on `WAV_DSP_STATE_READY` consume `*DSP_PCM_W`/`*DSP_PCM_R`, clear them,
  `*DSP_PCM_CTRL = WAV_DSP_STATE_START`.
- Close: `*DSP_PCM_CTRL = WAV_DSP_AUDIO_STATE_IDLE` (+ ABORT if running).
- Data path is interrupt-driven: the AP hooks `DP_D2C_PCM_P` (PCMRount to
  MCU interrupt) and refills the ring from the HISR.
- Ring read/write pointers are DSP_PCM_W/R at 0x82207E0E/0x82207E10.

### Logicrom SDK

Checked (waybyte/logicromsdk and friends): its only audio API targets the
RDA8910 chipset; the MT6261/MT2503 platform library contains no DSP,
DPRAM, PCM or AFE symbols or files. Logicrom adds nothing beyond the
MT2503 SDK for this project.

### Common-flag writers (AP source evidence)

- `ClearDSPAudioCommonFlag()` (media.c): `*DP2_AUDIO_ASP_COMMON_FLAG_1 = 0`
  right before `DSP_DynamicDownload(DDID_AudioHeader)`.
- `am.c` playback-on: `*DP2_AUDIO_ASP_COMMON_FLAG_1 |= 0x8` (RAMCODE path).
- No AP source ever writes the `Initialized` (0x20) bit - it is DSP-authored
  ("DSP start output SD"), and `pcmRouteService.c` only reads it.
- Open path also sets `DSP_AUDIO_FLEXI_CTRL` (0x82207CC8) |= 0x0005
  (FLEXI_VBI | FLEXI_SD) - now replicated in our `dsp_pcm_playback_on`.

### HW state of this unit

The DSP boots (handshake 0x5555/0x8888) but never leaves
`PCM_CTRL = INIT` (0x82207E0C), regardless of loaded module, ring
geometry, mailbox commands, or common-flag bits. See HW_PROBES P14.

## FM (FSPI @ 0xA0260000)

(pending - see HW_PROBES P13/P14 for the current decode)

## Camera

(pending)

## Bluetooth

- BTIF @ 0xA00B0000: RBR/THR 0x00, IER 0x04, IIR/FIFOCTRL 0x08, LSR 0x14
  (reset 0x60 = THRE|TEMT - matches our silent `sta=0060`), SLEEP_EN 0x48,
  DMA_EN 0x4C, RTOCNT 0x54, TRI_LVL 0x60, WAK 0x64, WAT_TIME 0x68.
  IRQ line 38 (BTIF).
- Clock/power (0xA0010310 CON0_SET, 0xA0010320 CON0_CLR; 0xA0180804
  TOPSM RM_PWR_CON1 bit2 PWR_ON, bit6 PWR_REQ_EN, bit13 PWR_RESET):
  park BT off; enable = CON0_CLR |= 0xA200, TOPSM |= 0x44, then BTIF
  power via 0xA0010328 = 2 (CON2_CLR bit1). Delays: 150 us / 30 us.
- BT subsystem 0xA3300000 (BT_CONFG), CIRQ 0xA331, DMA 0xA332, BTIF
  alias 0xA333, PKV 0xA334, TIM 0xA335, RF 0xA336, MODEM 0xA337.
  **Stock AP code never writes 0xA3300000** (only reads BT native clock
  0xA3350038 and FIFO windows) - so the core's silence is not a missing
  AP config write; it is clock/power/patch related. HCI bring-up sends
  Reset 0x0C03 then the MTK patch command 0xFCC4 from `@BTMre`.

## GSM / L1 / TDMA

- TDMA_base 0x83020000 (AP), clock gate = bit0 of 0x83000008
  (MODEMSYS_CG_CON2), **enable by writing 1 to 0x83000018** (CLR2) -
  `HW_TDMA_Start()` is exactly that single write.
- Offsets: TQ_CURRENT_COUNT +0x00, TQ_WRAP +0x04, TQ_WRAP_IMMEDIATE +0x08,
  TQ_EVENT_VALID +0x0C, DTIRQ +0x10, CTIRQ1 +0x14, CTIRQ2 +0x18,
  EVENT_ENA(n) +0x150+4n, TDMA_GBL_CON +0x4F0.
- GSM frame geometry: TQ_WRAP_COUNT 5000 quarter-bits (1250 bits x 4),
  TQ_VALIDATE_COUNT 4939, slot 625 qbits.
- **HW status 2026-12-23: TDMA started on the phone** (`wr 83000018 4 1`,
  then frame programming wrap=4999/event=4939/EVENT_ENA0=2); the
  counter at 0x83020000 ticks. The DSP PCM still does not start, so
  TDMA alone does not wake the DSP audio task.

## IDMA / DSP host interface

- IDMA_base 0x82000000: CM0 +0x000000, PM0 +0x100000, DM0 +0x200000;
  `DSP_CM_ADDR(page,addr) = 0x82000000|page<<16|addr<<2`,
  `DSP_PM_ADDR = 0x82100000|page<<16|addr<<1` (matches our write windows).
- Patch unit @0x82CC0000 (16 descriptors, addr/len/value), SHARE @0x82CA0000,
  SHAREG2 @0x83030000.
- DSP->MCU: IRQ 26, ctrl 0x82CA000C, status 0x82CA0010 (bits 2-7 =
  pending events), event words 0x82CA0058/5C/60/64/68/6C, task id
  +0x14. D2C ids: speech base 1, audio base 31 (PCMROUND 32, MP3 33,
  AAC 34...), other base 61 (DSP_DEAD 62). MCU->DSP doorbell:
  SHARE_M2DI1/2 @0x83030004/08 (our 0x838/0x839 writes live here).

## GSM / L1 / TDMA

(pending)

## PMU / clocks / TOPSM

(pending)
