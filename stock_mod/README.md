# Tier 3 — Replace the stock MMI task, keep stock MAUI

Goal: keep the 40 other stock tasks (GSM `L1/RR/MM/CC/CISS/SMS/SIM/L4`,
`DRVKBD`, `DRVBMT`, `USB`, `BT`, `AUDIO`, `GDI/GDC`, …) and replace **only**
the MMI task body with our own shell. Everything required to start is in
[`REQUIRED_INFO.md`](REQUIRED_INFO.md) — flash map, task-table record,
display/input/power surfaces, boot-state preservation list, probe ladder.

## Layout

```
stock_mod/
├── REQUIRED_INFO.md          # copied RE info pack (cold-start document)
├── tools/patch_tier3.py      # stock assertions → patched slot image + diff verify
├── payload/probe1_null_mmi.S # probe-1 stub source (bytes embedded in tool)
└── build/                    # generated slot images (gitignored via *.bin rule? no — see below)
```

## Probe 1 — null MMI (build + host-verify)

```sh
make -C stock_mod patch     # writes build/slot_null_mmi.bin (0xB93DC B)
make -C stock_mod verify    # diff-vs-stock audit: entry word + cave only
```

The patcher asserts, against pristine `../dump.bin`: GFH magic/`sig_type=0`/
`file_len=0xB8FDC`, the exact MMI record tuple, and the all-`0xFF` cave run.
It then sets record 57 `entry_ptr` (`0x1024D7A9` → `0x100C3001`) and writes
the spin stub at cave VA `0x100C3000`. Secondary at `0xC33DC` is untouched.

## Flashing probe 1 (hardware)

`lava_flasher.py [5]` rejects stock slot images (its validator wants an ARM
branch entry; stock entry is `LDR PC,[PC,#24]`). Use `mtk_dump` directly,
same invocation shape as the flasher's flash job. **Full 4 MB backup first**
(flasher `[4]` or `BUILD_AND_FLASH.md` §4), phone in BROM (`0E8D:0003`,
hold `0`/`*` while plugging in powered-off):

```sh
./mediatek_flash/mtk_dump --wait 30 connect simple_da mediatek_flash/payload/payload.bin 0x70008000 \
  write_flash 0xA000 0 0 stock_mod/build/slot_null_mmi.bin \
  read_flash 0xA000 0xB93DC stock_mod/build/verify.bin
# host-side: cmp stock_mod/build/slot_null_mmi.bin stock_mod/build/verify.bin
```

Expected probe-1 result: stock boots, GSM registers, panel dark, keys dead,
USB mass-storage still enumerates. If instead stock UI appears unchanged,
the ALICE_2-side task creation also matters (REQUIRED_INFO §3 caveat) —
record that finding before proceeding.

## Restore

Reflash the pristine slot slice (extract exactly the same range), or use
`lava_flasher.py [7]` full restore from `dump.bin`:

```sh
dd if=dump.bin of=stock_slot.bin bs=1 skip=40960 count=760508   # 0xA000, 0xB93DC
./mediatek_flash/mtk_dump --wait 30 connect simple_da mediatek_flash/payload/payload.bin 0x70008000 \
  write_flash 0xA000 0 0 stock_slot.bin
```

## Next probes (see REQUIRED_INFO §8)

2. Drawing + KPD-poll payload (port `firmware/hal/lcd.c` push path, linked
   at cave VA; cave is 988 B — larger payloads need the tail `0x300000+`
   after an XIP-exec probe, or a bigger cave hunt in primary gaps).
3. PMU/battery/backlight ownership.
4. KAL recv/free loop on inherited MMI Q; log ILM ids (telephony glue map).
5. Call/SMS screens.

Safety bounds are inherited from the main repo: never write
`0x000000–0x00A000` (signed BL1/EXT) or `0x2B5000–0x300000` (FTL/IMEI/RF).
