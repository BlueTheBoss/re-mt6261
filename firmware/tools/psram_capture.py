#!/usr/bin/env python3
"""Capture the PSRAM LZMA preset-dict history from the dumper payload.

Prereq: firmware/build/fw_dump_gfh.bin flashed to 0xA000 (see
docs/STOCK_RE.md §14), device booted on USB, enumerating as 0E8D:0003.
Reuses serial_mon's LibUSBConsole (repo root). Saves psram_history.bin
next to this script's build dir and, if ../dump.bin (repo root) and
liblzma are present, verifies sec-main decode with the captured dict.

Protocol: device prints HISTREADY, waits for 'G', then streams
HIST1 header + raw history + HISTEND fnv, followed by SEG2READY /
SEG21 / SEG2END (or optional error tail).
"""
import ctypes
import hashlib
import os
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", ".."))
sys.path.insert(0, ROOT)
from serial_mon import LibUSBConsole  # noqa: E402

HIST_LEN = 0x17F8E0


def fnv1a(data):
    h = 2166136261
    for b in data:
        h = ((h ^ b) * 16777619) & 0xFFFFFFFF
    return h


class Reader:
    def __init__(self, con):
        self.con = con
        self.buf = bytearray()

    def fill(self, timeout_s=120.0):
        t0 = time.time()
        last_log = -10
        while time.time() - t0 < timeout_s:
            chunk = self.con.read(512, timeout_ms=200)
            if chunk:
                self.buf += chunk
                return True
            elapsed = int(time.time() - t0)
            if elapsed >= last_log + 10:
                last_log = elapsed
                print("  waiting for device data...", flush=True)
        raise TimeoutError("no USB data (is the dumper payload running?)")

    def until(self, marker):
        while True:
            i = self.buf.find(marker)
            if i >= 0:
                end = i + len(marker)
                out = bytes(self.buf[:end])
                del self.buf[:end]
                return out
            self.fill()

    def exact(self, n):
        while len(self.buf) < n:
            self.fill(timeout_s=60.0)
        out = bytes(self.buf[:n])
        del self.buf[:n]
        return out

    def line(self):
        return self.until(b"\n").decode("ascii", "replace").strip()


def verify_decode(history):
    """Try liblzma raw decode of sec-main with preset dict (agent-6 §8)."""
    dump_path = os.path.join(ROOT, "dump.bin")
    if not os.path.exists(dump_path):
        print(f"[verify] {dump_path} not found, skipping decode check")
        return
    try:
        lib = ctypes.CDLL("liblzma.so.5")
    except OSError as e:
        print(f"[verify] liblzma unavailable ({e}), skipping")
        return

    class Opts(ctypes.Structure):
        _fields_ = [("dict_size", ctypes.c_uint32),
                    ("preset_dict", ctypes.c_void_p),
                    ("preset_dict_size", ctypes.c_uint32),
                    ("lc", ctypes.c_uint32), ("lp", ctypes.c_uint32),
                    ("pb", ctypes.c_uint32), ("mode", ctypes.c_int),
                    ("nice_len", ctypes.c_uint32), ("mf", ctypes.c_int),
                    ("depth", ctypes.c_uint32)]

    class Filter(ctypes.Structure):
        _fields_ = [("id", ctypes.c_uint64), ("options", ctypes.c_void_p)]

    lib.lzma_lzma_preset.argtypes = [ctypes.POINTER(Opts), ctypes.c_uint32]
    lib.lzma_raw_decoder.argtypes = [ctypes.c_void_p, ctypes.POINTER(Filter)]
    lib.lzma_code.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.lzma_end.argtypes = [ctypes.c_void_p]

    class Stream(ctypes.Structure):
        _fields_ = [
            ("next_in", ctypes.c_void_p),
            ("avail_in", ctypes.c_size_t),
            ("total_in", ctypes.c_uint64),
            ("next_out", ctypes.c_void_p),
            ("avail_out", ctypes.c_size_t),
            ("total_out", ctypes.c_uint64),
            ("allocator", ctypes.c_void_p),
            ("internal", ctypes.c_void_p),
            ("reserved_ptr1", ctypes.c_void_p),
            ("reserved_ptr2", ctypes.c_void_p),
            ("reserved_ptr3", ctypes.c_void_p),
            ("reserved_ptr4", ctypes.c_void_p),
            ("reserved_int1", ctypes.c_uint64),
            ("reserved_int2", ctypes.c_uint64),
            ("reserved_int3", ctypes.c_size_t),
            ("reserved_int4", ctypes.c_size_t),
            ("reserved_enum1", ctypes.c_int),
            ("reserved_enum2", ctypes.c_int),
        ]

    opts = Opts()
    lib.lzma_lzma_preset(ctypes.byref(opts), 6)
    opts.dict_size = 0x400000
    opts.lc, opts.lp, opts.pb = 2, 0, 2
    pbuf = ctypes.create_string_buffer(history, len(history))
    opts.preset_dict = ctypes.cast(pbuf, ctypes.c_void_p)
    opts.preset_dict_size = len(history)
    filt = (Filter * 2)()
    filt[0].id = 0x4000000000000001
    filt[0].options = ctypes.cast(ctypes.byref(opts), ctypes.c_void_p)
    filt[1].id = 0xFFFFFFFFFFFFFFFF
    strm = Stream()
    if lib.lzma_raw_decoder(ctypes.byref(strm), filt) != 0:
        print("[verify] raw_decoder init failed")
        return
    with open(dump_path, "rb") as fp:
        d = fp.read()
    stream = d[0xC344D:0x16CC1E]
    inbuf = ctypes.create_string_buffer(stream, len(stream))
    outbuf = ctypes.create_string_buffer(0x300000)
    strm.next_in = ctypes.cast(inbuf, ctypes.c_void_p)
    strm.avail_in = len(stream)
    strm.next_out = ctypes.cast(outbuf, ctypes.c_void_p)
    strm.avail_out = 0x300000
    ret = lib.lzma_code(ctypes.byref(strm), 3)
    total = strm.total_out
    out = ctypes.string_at(outbuf, total)
    lib.lzma_end(ctypes.byref(strm))
    print(f"[verify] sec-main decode: ret={ret} len={total} (expect 0x166FDC=1470428)")
    print(f"[verify] first64: {out[:64].hex()}")
    if total >= 0x166FDC:
        out_path = os.path.join(HERE, "..", "build", "secmain.bin")
        with open(out_path, "wb") as fp:
            fp.write(out[:0x166FDC])
        print(f"[verify] wrote {out_path} ({0x166FDC} bytes)")


def main():
    con = LibUSBConsole()
    print("connecting (retrying up to 60 s)...")
    t0 = time.time()
    while time.time() - t0 < 60:
        try:
            if con.connect(only_when_detached=False):
                break
        except Exception as e:
            print(f"  connect retry: {e}")
        time.sleep(0.5)
    else:
        print("ERROR: device 0E8D:0003 not found/enumerable")
        return 1

    try:
        r = Reader(con)
        r.until(b"HISTREADY")
        line = r.line()
        print(f"[dump] {line}")
        con.write(b"G")
        print("[dump] sent go, receiving history...")
        while True:
            hdr = r.line()
            if hdr.startswith("HISTREADY"):
                continue
            if hdr.startswith("HIST1 "):
                break
        print(f"[dump] {hdr}")
        history = r.exact(HIST_LEN)
        r.until(b"HISTEND")
        endline = r.line()
        print(f"[dump] {endline}")
        got_fnv = int(endline.split("fnv=")[-1].strip(), 16)
        calc = fnv1a(history)
        print(f"[dump] fnv host={calc:08X} device={got_fnv:08X} "
              f"{'OK' if calc == got_fnv else 'MISMATCH'}")

        out = os.path.join(HERE, "..", "build", "psram_history.bin")
        os.makedirs(os.path.dirname(out), exist_ok=True)
        with open(out, "wb") as fp:
            fp.write(history)
        print(f"[dump] wrote {out} ({len(history)} bytes) "
              f"sha256={hashlib.sha256(history).hexdigest()}")
        print(f"[dump] first64={history[:64].hex()}")

        try:
            r.until(b"SEG2READY")
            r.line()
            con.write(b"G")
            while True:
                hdr2 = r.line()
                if hdr2.startswith("SEG2READY"):
                    continue
                if hdr2.startswith("SEG21 "):
                    break
            print(f"[dump] {hdr2}")
            seg2 = r.exact(HIST_LEN)
            r.until(b"SEG2END")
            end2 = r.line()
            print(f"[dump] {end2}")
            ok2 = fnv1a(seg2) == int(end2.split("fnv=")[-1].strip().split()[0], 16)
            print(f"[dump] seg2 fnv {'OK' if ok2 else 'MISMATCH'}")
            seg2_path = os.path.join(HERE, "..", "build", "psram_seg2.bin")
            with open(seg2_path, "wb") as fp:
                fp.write(seg2)
            print(f"[dump] wrote {seg2_path} sha256={hashlib.sha256(seg2).hexdigest()}")
            # seg2 at entry should equal dump.bin flash slice @0x24C800
            dump_path = os.path.join(ROOT, "dump.bin")
            if os.path.exists(dump_path):
                with open(dump_path, "rb") as fp:
                    ref = fp.read()[0x24C800:0x24C800 + HIST_LEN]
                print(f"[dump] seg2 == flash[0x24C800:+0x17F8E0] (entry-time mirror): {seg2 == ref}")
        except Exception as e:
            print(f"[dump] seg2 dump skipped ({e}) — history already saved")
        verify_decode(history)
    finally:
        con.close()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
