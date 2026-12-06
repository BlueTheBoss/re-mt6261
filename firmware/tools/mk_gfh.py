#!/usr/bin/env python3
"""Wrap a raw binary linked at 0x1000A5B0 with a minimal unsigned MAUI GFH header
copied from dump.bin[0x00a000:0x00a5b0] with updated file_len."""

import struct
import sys

if len(sys.argv) != 4:
    print(f"Usage: {sys.argv[0]} <stock_dump.bin> <fw_raw.bin> <out_gfh.bin>")
    sys.exit(1)

stock_path, raw_path, out_path = sys.argv[1], sys.argv[2], sys.argv[3]

with open(stock_path, "rb") as f:
    f.seek(0x00A000)
    hdr = bytearray(f.read(0x5B0))

with open(raw_path, "rb") as f:
    payload = f.read()

total_len = len(hdr) + len(payload)
# Update FILE_INFO.file_len at offset 0x20 (little-endian uint32)
struct.pack_into("<I", hdr, 0x20, total_len)

with open(out_path, "wb") as f:
    f.write(hdr)
    f.write(payload)

print(f"Wrote {out_path}: GFH=0x{len(hdr):x}, payload=0x{len(payload):x}, total=0x{total_len:x}")
