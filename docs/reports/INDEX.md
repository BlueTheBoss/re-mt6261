# Reports Index — Lava A3 (MT6261)

All research reports live here (consolidated 2026-12-13 from the former
repo-root reports; bare filenames in cross-references still resolve —
all reports are co-located). Project docs remain in `../` (`docs/`).

## Reading order

| # | Report | Covers |
|---|---|---|
| 1 | [`../../README.md`](../../README.md) | Project overview, build/flash workflow, status |
| 2 | [`RESEARCH.md`](RESEARCH.md) | Consolidated stock-firmware RE campaign (flash/boot, inventories, decompression, errata) |
| 3 | [`RE2_CONSOLIDATION.md`](RE2_CONSOLIDATION.md) | 10-agent deep extraction: solves, errata E1–E22, gap register v2, firmware fix list. Track artifacts vendored in `re2-artifacts/<track>/` |
| 4 | [`../STOCK_RE.md`](../STOCK_RE.md) | Deepest wave-by-wave RE narrative (§§1–14) — still referenced by code comments |
| 5 | [`INTERNET_RESEARCH.md`](INTERNET_RESEARCH.md) | Comprehensive + internet research (merged): retail/variants, silicon, datasheets, tools, dumps, gated/missing |
| 6 | [`GSM_RESEARCH.md`](GSM_RESEARCH.md) | GSM subsystem: task map, LAPDm/SIM, DPRAM L1 windows, implementation ladder |
| 7 | [`AUDIO_RESEARCH.md`](AUDIO_RESEARCH.md) | Audio path (PcmSink/DPRAM/AFE) + fix specification |
| 8 | [`SD_RESEARCH.md`](SD_RESEARCH.md) | SD/MSDC + internal FTL/FAT12 + fix specification |
| 9 | [`SDK_SOURCES.md`](SDK_SOURCES.md) | Consolidated facts from public MTK SDK drops: DSP modules/DPRAM map/PcmSink, FM register semantics, BT/BTIF, GSM/TDMA, IDMA/D2C, PMU clock gates |

## Topic docs (in `docs/`)

`STOCK_RE.md` · `HARDWARE_NOTES.md` (incl. §10 memory/flash map, ex-FLASH_MAP) · `BUILD_AND_FLASH.md`
· `HW_PROBES.md` · `DESIGN.md` (incl. §Apps, ex-NEW_APPS) · `SCHEDULER.md` · [`../ROADMAP.md`](../ROADMAP.md)
