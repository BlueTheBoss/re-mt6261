#!/usr/bin/env python3
"""Tier-3 stock-MMI patcher: replace the MMI task entry with a cave payload.

Probe 1 (null-MMI): patches exactly two things in the primary slot image
(dump.bin[0xA000:0xC33DC], GFH untouched, secondary untouched):

  1. Task-config record 57 (MMI, file off 0x64998, VA 0x10064998):
     entry_ptr 0x1024D7A9 -> CAVE_VA|1 (Thumb).
  2. Code cave @ file 0xC3000 (VA 0x100C3000, in the verified all-0xFF
     padding 0xC2FD8..0xC33DC): payload bytes.

Every patched byte is asserted against the expected stock value first;
refuses to write if the dump does not match. Output is a standalone slot
image ready for: mtk_dump write_flash 0xA000 0 0 <out>   (see ../README.md).

Modes:
  null-mmi   probe-1 spin stub: Thumb `b .` (FE E7)
  verify     re-read an output image, diff against pristine dump, assert
             the only differences are the entry_ptr word + cave payload

Safety: output path must not be the dump itself; slot length is fixed at
0xB93DC (0xA000..0xC33DC); secondary GFH at 0xC33DC is never included.
"""
import argparse
import hashlib
import struct
import sys
from pathlib import Path

SLOT_OFF = 0xA000
SECONDARY_OFF = 0xC33DC
SLOT_LEN = SECONDARY_OFF - SLOT_OFF          # 0xB93DC
PRIMARY_FILE_LEN = 0xB8FDC                   # GFH file_len (ends 0xC2FDC)

MMI_RECORD_FILEOFF = 0x64988                 # VA 0x10064988
MMI_ENTRY_FILEOFF = MMI_RECORD_FILEOFF + 16  # VA 0x10064998
MMI_EXPECTED = (0x100BAA01, 0x100BAB91, 170, 6144, 0x1024D7A9, 0x05001E00)

CAVE_FILEOFF = 0xC3000
CAVE_VA = 0x100C3000
CAVE_END_FILEOFF = SECONDARY_OFF
FF_RUN_START = 0xC2FD8

# Probe-1 payload: Thumb `b .` (branch to self). Nucleus is preemptive, so
# a spinning MMI-priority task starves only lower-priority work; timer
# HISRs still preempt. This is a bring-up probe, not a shipping idle loop.
PROBE1_STUB = bytes([0xFE, 0xE7])


def fail(msg: str) -> None:
    print(f"patch_tier3: {msg}", file=sys.stderr)
    sys.exit(1)


def check_stock(dump: bytes) -> None:
    if len(dump) < 0x400000:
        fail(f"dump too small ({len(dump)} bytes, want >= 0x400000)")
    hdr = dump[SLOT_OFF:SLOT_OFF + 0x5B0]
    if hdr[0:4] != b"MMM\x01" or hdr[8:17] != b"FILE_INFO":
        fail("bad primary GFH magic/FILE_INFO at 0xA000")
    if hdr[0x1B] != 0:
        fail(f"primary sig_type={hdr[0x1B]}, want 0 (unsigned)")
    load_addr, file_len = struct.unpack_from("<II", hdr, 0x1C)
    jump_off = struct.unpack_from("<I", hdr, 0x30)[0]
    if load_addr != 0x1000A000 or jump_off != 0x5B0:
        fail(f"load/jump mismatch: load=0x{load_addr:x} jump=0x{jump_off:x}")
    if file_len != PRIMARY_FILE_LEN:
        fail(f"primary file_len=0x{file_len:x}, want 0x{PRIMARY_FILE_LEN:x}")
    rec = struct.unpack_from("<6I", dump, MMI_RECORD_FILEOFF)
    if rec != MMI_EXPECTED:
        fail(f"MMI record mismatch:\n  got  {[hex(x) for x in rec]}\n"
             f"  want {[hex(x) for x in MMI_EXPECTED]}")
    if dump[FF_RUN_START:SECONDARY_OFF] != b"\xff" * (SECONDARY_OFF - FF_RUN_START):
        fail("cave padding is not all-0xFF — dump differs from expected stock")


def build_slot(dump: bytes, payload: bytes) -> bytes:
    if len(payload) > CAVE_END_FILEOFF - CAVE_FILEOFF:
        fail(f"payload {len(payload)} B exceeds cave "
             f"{CAVE_END_FILEOFF - CAVE_FILEOFF} B")
    slot = bytearray(dump[SLOT_OFF:SECONDARY_OFF])
    struct.pack_into("<I", slot, MMI_ENTRY_FILEOFF - SLOT_OFF, CAVE_VA | 1)
    coff = CAVE_FILEOFF - SLOT_OFF
    slot[coff:coff + len(payload)] = payload
    return bytes(slot)


def verify(dump: bytes, slot: bytes) -> None:
    check_stock(dump)
    if len(slot) != SLOT_LEN:
        fail(f"slot len 0x{len(slot):x}, want 0x{SLOT_LEN:x}")
    stock_slot = dump[SLOT_OFF:SECONDARY_OFF]
    diffs = [i for i in range(SLOT_LEN) if slot[i] != stock_slot[i]]
    entry_off = MMI_ENTRY_FILEOFF - SLOT_OFF
    cave_off = CAVE_FILEOFF - SLOT_OFF
    allowed = set(range(entry_off, entry_off + 4)) | set(range(cave_off, SLOT_LEN))
    bad = [i for i in diffs if i not in allowed]
    if bad:
        fail(f"verify: unexpected diffs at slot offs {[hex(x) for x in bad[:8]]}")
    entry = struct.unpack_from("<I", slot, entry_off)[0]
    if entry != (CAVE_VA | 1):
        fail(f"verify: entry_ptr=0x{entry:08x}, want 0x{CAVE_VA | 1:08x}")
    n_cave = sum(1 for i in diffs if i >= cave_off)
    print(f"verify OK: entry_ptr=0x{entry:08x}, cave bytes changed={n_cave}, "
          f"diff bytes total={len(diffs)} (entry word + cave only)")


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    ap.add_argument("--dump", default="../dump.bin", help="pristine stock dump")
    ap.add_argument("--mode", choices=("null-mmi", "verify"), default="null-mmi")
    ap.add_argument("--out", help="slot image output (null-mmi mode)")
    ap.add_argument("--slot", help="slot image to verify (verify mode)")
    ap.add_argument("--payload", help="payload .bin to place in cave "
                                       "(default: probe-1 spin stub)")
    args = ap.parse_args()

    dump_path = Path(args.dump)
    if not dump_path.exists():
        fail(f"missing dump: {dump_path}")
    dump = dump_path.read_bytes()
    check_stock(dump)

    if args.mode == "verify":
        if not args.slot:
            fail("--slot required in verify mode")
        verify(dump, Path(args.slot).read_bytes())
        return 0

    if not args.out:
        fail("--out required in null-mmi mode")
    out_path = Path(args.out)
    if out_path.resolve() == dump_path.resolve():
        fail("refusing to overwrite the pristine dump")
    payload = Path(args.payload).read_bytes() if args.payload else PROBE1_STUB
    slot = build_slot(dump, payload)
    out_path.parent.mkdir(parents=True, exist_ok=True)
    out_path.write_bytes(slot)
    verify(dump, slot)
    print(f"wrote {out_path}: slot=0x{len(slot):x} @0x{SLOT_OFF:x}, "
          f"entry->0x{CAVE_VA | 1:08x}, payload={len(payload)} B, "
          f"sha256={hashlib.sha256(slot).hexdigest()}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
