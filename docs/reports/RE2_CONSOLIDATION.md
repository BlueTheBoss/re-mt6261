# RE2 Consolidation — 10-Agent Deep Extraction Campaign (2026-12-13)

**Scope:** ten parallel reverse-engineering tracks over `dump.bin` /
`brom.bin` and the regenerated images (`secmain.bin` @`0xF02684CC`,
`alice2_decomp_translated.bin` @`0x1024C800`, `primary.bin`
@`0x1000A5B0`), plus cross-dump comparison with public Nokia 150 / U8 /
kids-watch dumps. Track reports + key artifacts are vendored at
`docs/reports/re2-artifacts/<track>/` (copied 2026-12-13); the full
working trees (large disassembly extracts and sweeps) stay in
`/tmp/opencode/re2/<track>/` and are regenerable from the reports'
scripts and hashes.

| Track | Dir | Report focus |
|---|---|---|
| GSM L2/L3 | `re2/gsm/` | RR tables (712 rows), SIM pseudocode, LAPDm RX verdict, timers |
| DSP patches | `re2/dsp/` | Residual blob SOLVED, Island loader protocol, DDL verdict |
| FM + camera | `re2/fmcam/` | FM power/framing corrected, GC6133/6153 tables byte-exact |
| BT + audio | `re2/btaudio/` | Dead-code refined, AFE table (23), route-up caller, gate-byte fix |
| BROM/SFI | `re2/bromsfi/` | 30-byte BROM diff explained, **EF7016 DFCONFIG ready**, dispatcher |
| FTL/NVRAM | `re2/ftl/` | **Erase wrapper found**, write protocol, 107 LIDs, `MP33_004` absent |
| Cross-dump | `re2/xdump/` | GPRS-created answer per build, layouts, panel strings |
| Residual | `re2/residual/` | Coverage 26.68% → **29.05% verified** (42.93% probable ceiling) |
| SD DMA | `re2/sddma/` | CON=`0x16` traced, ctx defaults, DMA promotion sequence |
| USB/PMU/GPIO | `re2/usbpmu/` | Stock PID `0x0001`, PMU-latch diffs in custom FW, GPIO/keypad |

Confidence marks (V/S/U) are per track report. **Where this file and
older reports disagree, this file (RE2) wins** — see §2 errata.

---

## 1. Headline solves

1. **Island-B residual blob SOLVED (V, dsp track):** 16 concatenated raw
   LZMA1 streams (`{props=0x5D, dict=64 KiB}` + payload, size-terminated)
   → 46,826 B, sha256 `5115c3d0…c0e23`. They are **MMI font/resource
   assets #61–76** (sec-main descriptors @`0xF0380CCC…`), *not* DSP
   patches. Prior failures decoded *including* the header byte.
   Artifacts: `re2/dsp/residual_decoded.bin` + `sub01–16.bin`,
   `residual_attempts.log` (every attempt/params), `campaign_residual.py`.
2. **NOR erase wrapper FOUND (V, ftl track):** FTL `0x1003A396` → DAL
   `0x100BBA34`, range driver `0x100BBA80` (4K/32K/64K), SFI primitives
   `0x100BBD7A/D3C/404`; register-identical to DZ09 `SF_EraseBlock4K`.
3. **EF7016 DFCONFIG ready (V, bromsfi track):** stock COMBO_MEM_SFI
   idx3 @VA `0x10009BAC`: MAC `0x00010000`, DIRECT `0xEB0B57F0`,
   MISC `0x52F80000`, MISC2 `1`, DLY3 `0x24000024`, DRIVING `0x00020002`;
   DeviceID **`0x001670EF`**. Compilable snippet: `re2/bromsfi/ef7016_dfconfig.c`.
   → NOR erase/program is now fully implementable (DZ09 `sf.c` pattern +
   EF7016 config + stock erase wrapper semantics).
4. **RR FSM decoded (V, gsm track):** 712 msg×state rows (`rr_tables.csv`),
   state byte `ctx+0x1D`, log/no-op defaults pinned.
5. **Camera tables byte-exact (V, fmcam track):** GC6133 99 writes,
   GC6153 134 writes (`gc6133/6153_table.bin/.csv`), ID semantics:
   GC6133 `F0==0xBA`; GC6153 16-bit `(F0<<8)|F1==0x6153`.
6. **AFE route-up & full clock table (V, btaudio track):** all 23 modes
   (`afe_clock_table.csv`); true speaker-up caller `0xF0306FDC`
   (`[0x82CD001C]|=0x20` + apply(1,0)) with ON/OFF snapshots for the
   `audafe` HW probe.
7. **GPRS question answered per build (V, xdump track):** Lava + Nokia 150
   = GSM-only (data tasks NULL). Kids-watch `_gprs` build *creates*
   LLC/SNDCP/SM/TCPIP/SOC (+REASM/RATDM/ABM) but not PPP/DATA/WAP.
   U8 clone: no task table in primary (created set U; ALICE has LLC/SM
   timers only).
8. **SD DMA verdict sequence (V/S, sddma track):** CON=`0x16` traced for
   aligned CMD17; channel byte is RAM-load-image (never written in
   primary — U); test `sddma 0 1 0x16` first after applying the §3 delta.
9. **Primary coverage corrected (V, residual track):** root cause found —
   `sweep_gap.py` never followed *conditional* branches (`bne/beq…` ≠
   `b`). BT blob bounds proven `0x1007C9E6–0x10083C0E`; 18 false positives
   REMOVEd; verified code now **219,702 B (29.05%)**, probable ceiling
   42.93% (not hunt-verified, listed separately).

## 2. Errata to earlier reports (RE2 wins)

| # | Earlier claim | Correction (track) |
|---|---|---|
| E1 | `0x1003A564/584` are raw NOR read/byte-program primitives | FTL ops-table dispatches; raw path is DAL `0x100BBxxx` (ftl) |
| E2 | `0x1000B058/070` word-program veneers | SRAM-veneer field store/load helpers, never NOR writes (ftl) |
| E3 | FTL = 75 blocks | **73 blocks** (65×`39`, 1×`3D`, 7×`FD`) + 2 backup-pool (ftl) |
| E4 | SIM dispatcher → 17 sec-main bodies | **48 case bodies** veneer-resolved (11 mapped, rest EB660-table U) (gsm) |
| E5 | `L2_rand_fill_bit` @ S+0x124 | LAPDm runtime ctx+0x124; S+0x124 is code (gsm) |
| E6 | LAPDm RX parser "in RR bodies" (U) | **Proof-of-absence:** stock L1 delivers field-decoded primitives; no wire parser exists (scoped V-negative) (gsm) |
| E7 | DZ09 `DDL_*` trio is the DSP load handshake | **Unused in this build** (zero refs); real handshake = `7E76/7E78+7CF4+83030008` (dsp) |
| E8 | Island residual = candidate DSP patch | Font/resource assets #61–76 (dsp) |
| E9 | PcmSink gate at `ctx+0x0A` | Gate byte is **`ctx+0x2A`** (btaudio) |
| E10 | AFE table @`0xF036BAC0` built by `0x10033DF0` copy | Two copies: copy dst `0xF008C454` ≠ apply-fn table `0xF036BAC0` (btaudio) |
| E11 | `0x10028ADB` is a DPRAM sink reference | False positive (unaligned overlap in getter) (btaudio) |
| E12 | Custom "tick word" for BT params | Stock is PRNG seed/step + `uidivmod(~0)` (btaudio) |
| E13 | FM power = PMU `0xA0700Axx` sequence | Those are **charger** regs; real FM power = VCAMA LDO via DCL id8 (fmcam) |
| E14 | FM CTRL table entries are delays | CTRL tune streams to regs 90/91/92 (fmcam) |
| E15 | GC6153 ID = regs `0x61:0x53` | 16-bit value compare `(F0<<8)|F1==0x6153` (fmcam) |
| E16 | GC6133 table ~101 writes, GC6153 ~110 | **99** and **134** writes (fmcam) |
| E17 | MSDC builder arg0=cmd, FIFO-clear-before-arm, `0x1000EC24` entry | arg0=buffer ptr; no pre-arm FIFO clear; entry `0x1000EC0C`, DMAEN @`0x1000EC1C` (sddma) |
| E18 | `msdc_clear_fifo()` bit2 toggle mirrors stock | Stock toggles bit1 (RST) (sddma) |
| E19 | BROM diff = per-device variation | 30-byte fill-pattern artifact, never executed; Ruslan `.s` is raw linear objdump (Thumb garbage) (bromsfi) |
| E20 | EF7016 DeviceID `0x001760EF` (assumed) | **`0x001670EF`** (bromsfi) |
| E21 | Keypad map extractable from flash | 72-entry table is **RAM-filled**; END = analog bit, not matrix (usbpmu) |
| E22 | SD_RESEARCH GC/FD semantics | GC erases in-use blocks + restamps FD/3D; repair-FF claims via `0x10029CD4` (ftl) |

## 3. Firmware bugs found (fix list, priority order)

From usbpmu/fmcam/sddma/btaudio diffs vs stock (verify in-tree before patching):

1. **FM power writes charger registers** (`fm_power_enable` → `0xA0700A00…`):
   remove; implement DCL VCAMA enable + FSPI reset sequence from fmcam REPORT §A4/A9.
2. **PMU WDT timeout `0x37` written to CHR_CON9 (`0xA0700A24`)** — wrong
   register; stock target is ABIST_CON1 (`0xA0700024`).
3. **PMU latch order/commits:** POWERKEY1/2 must be one commit *before*
   latch (`0x100264C4`); add missing `AL_DOW := TC_DOW` copy; OSC32CON
   needs unlock sequence (`1A57→2B68→0407/040F`), not direct write.
4. **SD DMA delta:** DMAEN set before GDMA programming; drop pre-arm
   `msdc_clear_fifo()`; clear DMAEN after DATSTA classify; test
   `sddma 0 1 0x16` (fallbacks in sddma REPORT).
5. **Audio gate byte:** PcmSink gate is `ctx+0x2A` — check `audio_pcm.c`
   ctx use; route-up stable state from `0xF0306FDC` snapshots (btaudio B2).
6. **BT tick word:** replace approximation with PRNG-seed semantics if
   `btpatch seq` HW test shows param mismatch (btaudio A3).

## 4. Gap register v2 (supersedes GSM_RESEARCH §6 / DEEP §5)

**CLOSED by RE2:** residual blob identity; Island loader protocol + all
callers; NOR erase wrapper + EF7016 config (implementation-ready);
RR FSM tables; SIM body pseudocode; L1/L1_2 handler sets; timer table;
FM power/framing/init (firmware fix pending §3.1); camera tables/IDs/
power/SCCB semantics; AFE clock table + route-up caller; BT dead-code
verdict + script/LID79 (byte-verified); BROM diff; stock USB PID/strings;
PMU latch exact sequence; GPIO board table; FTL inventory + `MP0C_003`
structure (1000×44 B); `MP33_004` **absent** from device FTL; GPRS-created
answer for Lava/Nokia/Kids; primary coverage corrected (29.05% verified);
SD DMA CON value + promotion sequence.

**PARTIAL:** LAPDm RX (no parser exists — design L1 shim to deliver
field-decoded primitives; T200-expiry→RR delivery still U); SIM remaining
37 dispatcher cases (EB660 table U); U8-clone created-set (needs
preset-dict sec-main reconstruction — method exists in RE2 dsp track);
keypad remaining 52 indices + MEM-bit→KCOL mapping (RAM table, HW-probed
only); USB EP/class triple (ROM2 builder); SD DMA channel (RAM value U —
HW sweep decides); primary probable tier (104,977 B, needs proper
conditional-branch traversal re-run with fixed sweep).

**STILL OPEN (no binary answer exists):** DSP microcode location/format
(ROM base + Island-A tables is the evidenced mechanism; DZ09 DDL unused);
RF calibration LID field semantics; ZB1803 RF front-end parts (schematics
gated); A3-verified dial codes; variant HW deltas beyond build strings.

**HW-ONLY (unchanged):** panel fitted, camera fitted/ID, `audafe`/
`auddsp`/`audsine` verdicts, `btpatch down` events, `fmprobe` readbacks,
`sddma match=1`, `cam10` waveform.

## 5. Artifact index (RE2)

| Dir | Key artifacts |
|---|---|
| `re2/gsm/` | REPORT.md (592 L), rr_tables.csv (712), sim_bodies.csv (57), timers.csv (16) |
| `re2/dsp/` | REPORT.md, residual_decoded.bin (46,826 B) + sub01–16, loader_disasm.txt, ddl_sites.csv, residual_attempts.log, campaign scripts |
| `re2/fmcam/` | REPORT.md, cam_power_seq.md, fm_init_table.csv (31), fm_fspi_sites.csv (139), gc6133/6153_table.bin/.csv |
| `re2/btaudio/` | REPORT.md (291 L), afe_clock_table.csv (23), bt_lid79_default.bin (47 B), bt_hci_script.bin/.csv, btaudio_sites.csv (54) |
| `re2/bromsfi/` | REPORT.md, brom_diff.csv (30), ef7016_dfconfig.c, sfi_init_sites.csv (26), mt6261_BootROM_Source.s |
| `re2/ftl/` | REPORT.md, erase_hunt.csv, nvram_lids.csv (107), ftl_files.csv (63) |
| `re2/xdump/` | REPORT.md, tasks_*.csv ×4, comparison.csv (110×4), summary.json, decompressed ALICE trees |
| `re2/residual/` | REPORT.md, functions_addendum.csv (35), bt_audit.csv, cluster_summary.csv, accounting.json |
| `re2/sddma/` | REPORT.md, msdc_ctx_defaults.csv, cmd_templates.csv (23), disasm extracts |
| `re2/usbpmu/` | REPORT.md (283 L), usb_descriptors.csv/.bin, gpio_board_table.csv (0–55), keypad_matrix.csv (72) |

Deliverables (REPORT.md + CSVs/bins/scripts) are vendored under
`docs/reports/re2-artifacts/<track>/`; large disassembly extracts stay in
`/tmp/opencode/re2/` and are regenerable. Track reports are the
authoritative detail; this file is the index + errata + fix list.
