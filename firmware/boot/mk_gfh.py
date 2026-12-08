#!/usr/bin/env python3
"""Wrap a raw binary linked at 0x1000A5B0 with a minimal unsigned MAUI GFH header
copied from dump.bin[0x00a000:0x00a5b0] with updated file_len.

The stock header is validated before use so that a wrong/truncated dump fails
loudly instead of producing an unbootable image.
"""

import struct
import sys

GFH_OFFSET = 0x00A000
GFH_SIZE = 0x5B0
LOAD_ADDR = 0x1000A000
SIG_TYPE = 0x00


def fail(msg: str) -> None:
    print(f"mk_gfh: {msg}", file=sys.stderr)
    sys.exit(1)


def main() -> int:
    if len(sys.argv) != 4:
        print(f"Usage: {sys.argv[0]} <stock_dump.bin> <fw_raw.bin> <out_gfh.bin>",
              file=sys.stderr)
        return 1

    stock_path, raw_path, out_path = sys.argv[1], sys.argv[2], sys.argv[3]

    with open(stock_path, "rb") as f:
        f.seek(GFH_OFFSET)
        hdr = bytearray(f.read(GFH_SIZE))

    if len(hdr) != GFH_SIZE:
        fail(f"{stock_path} is too short to contain the 0x{GFH_SIZE:x}-byte GFH header")

    magic = bytes(hdr[0:4])
    if magic != b"MMM\x01":
        fail(f"{stock_path}: bad GFH magic {magic!r} at 0x{GFH_OFFSET:x}")
    if bytes(hdr[8:17]) != b"FILE_INFO":
        fail(f"{stock_path}: missing FILE_INFO tag at 0x{GFH_OFFSET + 8:x}")
    # FILE_INFO_v1 field offsets (verified vs stock headers, see
    # docs/STOCK_RE.md §2): sig_type is a u8 at +0x1B, offset u32 at +0x28,
    # jump_offset u32 at +0x30. (Older revisions checked +0x17/+0x28 here --
    # those are the top byte of file_ver and `offset`; they coincide with
    # sig/jump only in the stock header.)
    if hdr[0x1B] != SIG_TYPE:
        fail(f"{stock_path}: unexpected sig_type={hdr[0x1B]} (want {SIG_TYPE})")

    load_addr, stock_len = struct.unpack_from("<II", hdr, 0x1C)
    hdr_off = struct.unpack_from("<I", hdr, 0x28)[0]
    jump_off = struct.unpack_from("<I", hdr, 0x30)[0]
    if load_addr != LOAD_ADDR:
        fail(f"{stock_path}: load_addr=0x{load_addr:08x} (want 0x{LOAD_ADDR:08x})")
    if not (GFH_SIZE <= stock_len <= 0x400000):
        fail(f"{stock_path}: implausible stock file_len=0x{stock_len:x}")
    if jump_off != GFH_SIZE or hdr_off != GFH_SIZE:
        fail(f"{stock_path}: offset/jump_off=0x{hdr_off:x}/0x{jump_off:x} "
             f"(want 0x{GFH_SIZE:x})")

    with open(raw_path, "rb") as f:
        payload = f.read()
    if len(payload) < 4:
        fail(f"{raw_path} is empty")
    entry = int.from_bytes(payload[:4], "little")
    if ((entry >> 25) & 0x7) != 0x5:
        # ARM branch: bits [27:25] == 0b101
        fail(f"{raw_path} does not start with an ARM branch (0x{entry:08x})")

    total_len = len(hdr) + len(payload)
    if total_len > 0x210000:
        fail(f"wrapped image (0x{total_len:x}) exceeds the 0x00A000..0x2B0000 slot (settings pool reserved above)")

    # Update FILE_INFO.file_len at offset 0x20 (little-endian uint32)
    struct.pack_into("<I", hdr, 0x20, total_len)

    with open(out_path, "wb") as f:
        f.write(hdr)
        f.write(payload)

    print(f"Wrote {out_path}: GFH=0x{len(hdr):x}, payload=0x{len(payload):x}, "
          f"total=0x{total_len:x}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
