#!/usr/bin/env python3
"""lava_dbg.py — host-side debug/test client for the MT6261 firmware console.

Stdlib only. Talks to /dev/ttyACM0 (cdc_acm) with strict one-command-at-a-time
discipline (the device RX path drops bytes under bursts): short single write,
then silence until the response END terminator (v2) or an idle gap (legacy).

Examples:
  python3 lava_dbg.py ver
  python3 lava_dbg.py diag --json
  python3 lava_dbg.py smoke --out caps/pre/
  python3 lava_dbg.py peek 0xA0020400
  python3 lava_dbg.py poke 0xA0020304 4 0x1 --yes
  python3 lava_dbg.py log --tail 20
  python3 lava_dbg.py repl
  python3 lava_dbg.py batch probes/smoke.txt

Never run concurrently with serial_mon.py (it steals the CDC interface).
Write-deny ranges mirror the device-side dbg_denied() table; the device
check is authoritative — --force/--yes only bypass this host layer.
"""
import argparse
import datetime
import fnmatch
import glob
import hashlib
import json
import os
import re
import select
import shlex
import sys
import termios
import time

# --------------------------------------------------------------------------
# Write denylist (mirror of device dbg_denied ranges; (lo, hi, why))
# --------------------------------------------------------------------------
DENY_WRITE = [
    (0xA0710000, 0xA071FFFF, "RTC power latch"),
    (0xA0700A80, 0xA0700BFF, "STRUP"),
    (0xA0700000, 0xA070FFFF, "PMU (driver-owned; use named commands)"),
    (0xA0510000, 0xA051FFFF, "EMI_REMAP/SFI"),
    (0xA0030000, 0xA003FFFF, "WDT"),
    (0xA0900000, 0xA090FFFF, "USB ctrl (kills console)"),
    (0xA0010100, 0xA00101FF, "IOCFG/CLK"),
    (0xA0170000, 0xA017FFFF, "PLL"),
    (0xA0010300, 0xA001032F, "clock gates"),
    (0xA0530000, 0xA053FFFF, "CACHE"),
    (0xA0540000, 0xA054FFFF, "MPU"),
    (0x00000000, 0x000000FF, "exception vectors"),
    (0x10000000, 0x103FFFFF, "XIP flash (running code)"),
]
# Reads with destructive side effects: only via owning driver commands.
DENY_READ_SIDEFX = {
    0xA0900020: "USB EP0 FIFO",
    0xA0900024: "USB EP1 FIFO",
    0xA00B0000: "BTIF_DATA",
    0xA0120000: "I2C_DATA",
    0xA0450F90: "LCD_SIF_DATA",
    0xA00C0010: "GPT_STA (read-clear)",
}

ASYNC_RE = re.compile(r"^(\[\d+\.\d+\s|!|KPD\s|CHG=|HS=)")


def deny_reason(addr):
    for lo, hi, why in DENY_WRITE:
        if lo <= addr <= hi:
            return why
    return None


class DbgError(Exception):
    def __init__(self, msg, code=1):
        super().__init__(msg)
        self.code = code


# --------------------------------------------------------------------------
# Transport
# --------------------------------------------------------------------------
class Link:
    def __init__(self, port, verbose_async=True):
        self.port = port
        self.fd = None
        self.usb = None
        self.buf = bytearray()
        self.legacy = False
        self.verbose_async = verbose_async
        self._open()

    def _open(self):
        if self.port == "usb":
            try:
                from serial_mon import LibUSBConsole
                self.usb = LibUSBConsole()
                if not self.usb.connect(only_when_detached=False):
                    self.usb.shutdown()
                    self.usb = None
                    raise DbgError("could not claim MT6261 bulk USB console", code=3)
            except DbgError:
                raise
            except Exception as exc:
                raise DbgError(f"direct USB console unavailable: {exc}", code=3) from exc
            self.buf = bytearray()
            return
        try:
            self.fd = os.open(self.port, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)
            raw = termios.tcgetattr(self.fd)
            raw[0] = 0
            raw[1] = 0
            raw[3] = 0
            raw[2] = termios.B115200 | termios.CREAD | termios.CLOCAL
            raw[6][termios.VMIN] = 0
            raw[6][termios.VTIME] = 0
            termios.tcsetattr(self.fd, termios.TCSANOW, raw)
            termios.tcflush(self.fd, termios.TCIOFLUSH)
            self.buf = bytearray()
        except (OSError, termios.error) as exc:
            self.close()
            raise DbgError(f"could not open serial port {self.port}: {exc}", code=3) from exc

    def close(self):
        if self.usb is not None:
            self.usb.shutdown()
            self.usb = None
        if self.fd is not None:
            try:
                os.close(self.fd)
            except OSError:
                pass
            self.fd = None

    def _fill(self, timeout):
        if self.usb is not None:
            try:
                data = self.usb.read(4096, max(1, int(timeout * 1000)))
            except Exception as e:
                raise DbgError(f"device gone (USB): {e}", code=3) from e
            self.buf += data
            return bool(data)
        r, _, _ = select.select([self.fd], [], [], timeout)
        if not r:
            return False
        try:
            data = os.read(self.fd, 4096)
        except BlockingIOError:
            return False
        except OSError as e:
            raise DbgError(f"device gone (EIO): {e}", code=3)
        if not data:
            raise DbgError("serial stream closed", code=3)
        self.buf += data
        return True

    def _pop_line(self):
        i = self.buf.find(b"\n")
        if i < 0:
            return None
        line = bytes(self.buf[:i]).decode(errors="replace").rstrip("\r")
        del self.buf[: i + 1]
        return line

    def _drain(self, seconds):
        end = time.time() + seconds
        got = []
        while time.time() < end:
            self._fill(max(0.0, end - time.time()))
            while True:
                ln = self._pop_line()
                if ln is None:
                    break
                got.append(ln)
        return got

    def sync(self):
        """Sacrificial sync: first line after open is eaten by cdc_acm."""
        time.sleep(0.15)
        self._drain(0.3)
        self._write(b"ver\r\n")
        lines, status = self._read_until_end("ver", 2.0)
        if status is not None:
            self.legacy = False
            return lines
        # Legacy firmware has no END framing: resync with `i`, retry ver once.
        self._write(b"i\r\n")
        self._drain(1.0)
        self._write(b"ver\r\n")
        lines, status = self._read_until_end("ver", 2.0)
        self.legacy = status is None
        if self.legacy:
            print("warning: legacy firmware (no END framing); idle-gap mode",
                  file=sys.stderr)
        return lines

    def _write(self, data):
        if len(data) > 60:
            raise DbgError(f"command too long ({len(data)} > 60 B): {data!r}", code=2)
        if self.usb is not None:
            try:
                self.usb.write(data)
                return
            except Exception as e:
                raise DbgError(f"USB write failed: {e}", code=3) from e
        view = memoryview(data)
        while view:
            n = os.write(self.fd, view)
            view = view[n:]

    def _write_raw(self, data):
        if self.usb is not None:
            try:
                self.usb.write(data)
                return
            except Exception as e:
                raise DbgError(f"USB payload write failed: {e}", code=3) from e
        view = memoryview(data)
        while view:
            n = os.write(self.fd, view)
            view = view[n:]

    def _read_until_end(self, name, timeout):
        lines = []
        end = time.time() + timeout
        last_rx = time.time()
        while time.time() < end:
            self._fill(min(0.2, max(0.0, end - time.time())))
            while True:
                ln = self._pop_line()
                if ln is None:
                    break
                last_rx = time.time()
                if ASYNC_RE.match(ln):
                    if self.verbose_async:
                        print(ln, file=sys.stderr)
                    continue
                if ln.startswith("END "):
                    parts = ln.split()
                    if len(parts) >= 3 and parts[1] == name and parts[2].startswith("rc="):
                        try:
                            return lines, int(parts[2][3:])
                        except ValueError:
                            pass
                    continue
                lines.append(ln)
            if self.legacy and lines and (time.time() - last_rx) > 0.3:
                return lines, None
            if not self.legacy and not lines and (time.time() - last_rx) > timeout:
                break
        return lines, None

    def read_exact(self, n, timeout=3.0):
        end = time.time() + timeout
        while len(self.buf) < n:
            if time.time() >= end:
                raise DbgError(f"timeout reading {n} binary bytes "
                               f"(got {len(self.buf)})", code=3)
            self._fill(min(0.2, max(0.0, end - time.time())))
        out = bytes(self.buf[:n])
        del self.buf[:n]
        return out

    def cmd_binary(self, addr, length, timeout=3.0):
        """mb chunk: header line, raw bytes, END line with fnv."""
        self._write(f"mb {addr:X} {length:X}".encode() + b"\r\n")
        # consume lines until MB header
        end = time.time() + timeout
        while time.time() < end:
            self._fill(min(0.2, max(0.0, end - time.time())))
            ln = self._pop_line()
            if ln is None:
                continue
            if ASYNC_RE.match(ln):
                if self.verbose_async:
                    print(ln, file=sys.stderr)
                continue
            if ln.startswith("MB "):
                break
            if ln.startswith("ERR"):
                raise DbgError(f"mb refused: {ln}", code=2)
        else:
            raise DbgError("timeout waiting for MB header", code=3)
        data = self.read_exact(length, timeout=timeout)
        # END line follows (may need a fill)
        fnv = None
        end = time.time() + timeout
        while time.time() < end and fnv is None:
            self._fill(min(0.2, max(0.0, end - time.time())))
            ln = self._pop_line()
            if ln is None:
                continue
            m = re.search(r"fnv=([0-9A-Fa-f]{8})", ln)
            if ln.startswith("END mb") and m:
                fnv = int(m.group(1), 16)
        if fnv is None:
            raise DbgError("timeout waiting for END mb", code=3)
        got = fnv1a32(data)
        if got != fnv:
            raise DbgError(f"mb fnv mismatch: device {fnv:08X} host {got:08X}",
                           code=3)
        time.sleep(0.03)
        return data

    def fw_chunk(self, off, data, total, timeout=30.0):
        """fwraw: hand one chunk of raw image bytes to the staging buffer."""
        fnv = fnv1a32(data)
        self._write((f"fwraw {off:X} {len(data):X} {fnv:08X} {total:X}").encode() + b"\r\n")
        end = time.time() + timeout
        while time.time() < end:
            self._fill(min(0.2, max(0.0, end - time.time())))
            ln = self._pop_line()
            if ln is None:
                continue
            if ASYNC_RE.match(ln):
                continue
            if ln.startswith("FWRRAW ready"):
                break
            if ln.startswith("ERR"):
                raise DbgError(f"fwraw refused: {ln}", code=2)
        else:
            raise DbgError("timeout waiting for FWRRAW ready", code=3)
        self._write_raw(data)
        end = time.time() + timeout
        while time.time() < end:
            self._fill(min(0.2, max(0.0, end - time.time())))
            ln = self._pop_line()
            if ln is None:
                continue
            if ASYNC_RE.match(ln):
                continue
            if ln.startswith("FWRRAW ok"):
                return int(ln.split()[2], 16)
            if ln.startswith("ERR"):
                raise DbgError(f"fwraw failed: {ln}", code=3)
        raise DbgError("timeout waiting for FWRRAW ok", code=3)

    def cmd(self, line, timeout=2.0, write=False):
        """Send one command, wait for its full response. Returns (lines, rc)."""
        if self.fd is None and self.usb is None:
            self._open()
        self._write(line.encode() + b"\r\n")
        name = line.split()[0] if line.split() else ""
        lines, status = self._read_until_end(name, timeout)
        time.sleep(0.03)  # >=30 ms inter-command gap (3x device poll)
        if status is None and not self.legacy:
            if write:
                raise DbgError(
                    f"no response to write command {line!r} — device may "
                    f"have applied it; not retrying", code=4)
            # one resync retry for read-only commands
            self.sync()
            self._write(line.encode() + b"\r\n")
            lines, status = self._read_until_end(name, timeout)
            if status is None:
                raise DbgError(f"timeout waiting for response to {line!r}", code=3)
        if any(ln.startswith("ERR ") for ln in lines) and not status:
            status = -1
        return lines, status or 0


def find_port(explicit):
    if explicit:
        return explicit
    cands = sorted(glob.glob("/dev/ttyACM*"))
    if cands:
        return cands[0]
    return "usb"


def parse_int(s):
    return int(s, 0)


# --------------------------------------------------------------------------
# Commands (device protocol v2; legacy spellings where they exist)
# --------------------------------------------------------------------------
class Ctx:
    def __init__(self, link, args):
        self.link = link
        self.args = args

    def out(self, lines):
        if self.args.json:
            print(json.dumps(lines, indent=1))
        else:
            for ln in lines:
                print(ln)

    def run(self, line, timeout=2.0, write=False):
        lines, rc = self.link.cmd(line, timeout=timeout, write=write)
        if rc:
            detail = " ".join(lines) or f"device returned {rc}"
            raise DbgError(f"{line.split()[0]} failed: {detail}")
        return lines


def kv_parse(lines):
    """Parse KEY=value tokens from the first line(s) into a dict."""
    d = {}
    for ln in lines:
        for tok in ln.split():
            if "=" in tok:
                k, v = tok.split("=", 1)
                d[k] = v
    return d


def cmd_ver(ctx):
    lines = ctx.run("ver")
    ctx.out(lines)
    return 0


def _timesync_cmd():
    now = datetime.datetime.now().astimezone()
    off = now.utcoffset()
    tz_min = int(off.total_seconds() // 60) if off is not None else 0
    return (f"timesync {now.year} {now.month} {now.day} "
            f"{now.hour} {now.minute} {now.second} {tz_min}")


def cmd_timesync(ctx):
    lines = ctx.run(_timesync_cmd())
    ctx.out(lines)
    return 0


def run_sync_watch(args):
    """Watch for USB /dev/ttyACM* connect and sync date/time automatically."""
    was_present = False
    print("sync-watch: waiting for USB CDC device (/dev/ttyACM*)...", flush=True)
    while True:
        try:
            port = args.port if (args.port and os.path.exists(args.port)) else None
            if port is None and not args.port:
                ports = sorted(glob.glob("/dev/ttyACM*"))
                port = ports[0] if ports else None
            if port and not was_present:
                time.sleep(0.8)
                link = None
                try:
                    link = Link(port, verbose_async=False)
                    link.sync()
                    now = datetime.datetime.now()
                    lines, rc = link.cmd(_timesync_cmd(), timeout=3.0)
                    for l in lines:
                        print(f"[{now.strftime('%H:%M:%S')}] {l}", flush=True)
                    was_present = (rc == 0)
                except Exception as e:
                    print(f"sync-watch: {e}", file=sys.stderr, flush=True)
                finally:
                    if link is not None:
                        link.close()
            elif not port and was_present:
                was_present = False
                print("sync-watch: USB disconnected, re-armed", flush=True)
            time.sleep(0.5)
        except KeyboardInterrupt:
            return 0


def cmd_diag(ctx):
    lines = ctx.run("diag") if not ctx.link.legacy else ctx.run("i")
    if ctx.args.json:
        d = kv_parse(lines)
        # numeric coercion where possible
        for k in list(d):
            try:
                d[k] = int(d[k], 0)
            except ValueError:
                pass
        print(json.dumps(d, indent=1))
    else:
        ctx.out(lines)
    return 0


def cmd_tick(ctx):
    lines = ctx.run("tick") if not ctx.link.legacy else ctx.run("i")
    ctx.out(lines)
    return 0


def cmd_peek(ctx):
    addr = parse_int(ctx.args.addr)
    sz = ctx.args.size
    if addr in DENY_READ_SIDEFX and not ctx.args.allow_sidefx:
        raise DbgError(f"read of {addr:#010x} has side effects "
                       f"({DENY_READ_SIDEFX[addr]}); use --allow-sidefx "
                       f"or the owning driver command", code=2)
    if ctx.link.legacy or sz == 4:
        # legacy p only does aligned 32-bit
        lines = ctx.run(f"p{addr:X}")
    else:
        lines = ctx.run(f"rd {addr:X} {sz}")
    ctx.out(lines)
    return 0


def cmd_poke(ctx):
    addr = parse_int(ctx.args.addr)
    val = parse_int(ctx.args.value)
    reason = deny_reason(addr)
    if reason and not ctx.args.force:
        raise DbgError(f"write to {addr:#010x} denied ({reason}); "
                       f"use --force to bypass host check (device still "
                       f"enforces its denylist)", code=2)
    if not ctx.args.yes:
        raise DbgError("poke requires --yes", code=2)
    if ctx.link.legacy or ctx.args.size == 4:
        lines = ctx.run(f"w{addr:X}={val:X}", write=True)
    else:
        lines = ctx.run(f"wr {addr:X} {ctx.args.size} {val:X}", write=True)
    ctx.out(lines)
    return 0


def fnv1a32(data):
    h = 0x811C9DC5
    for b in data:
        h ^= b
        h = (h * 0x01000193) & 0xFFFFFFFF
    return h


def cmd_memdump(ctx):
    addr = parse_int(ctx.args.addr)
    length = parse_int(ctx.args.length)
    out = bytearray()
    chunk = 0x100
    off = 0
    while off < length:
        n = min(chunk, length - off)
        if ctx.args.binary:
            if ctx.link.legacy:
                raise DbgError("binary memdump requires protocol-v2 firmware "
                               "(mb); use --text on legacy firmware", code=2)
            data = ctx.link.cmd_binary(addr + off, n, timeout=3.0)
            out += data
            off += n
            continue
        else:
            lines = ctx.run(f"md {addr+off:X} {n:X}", timeout=3.0)
            for ln in lines:
                m = re.match(r"^[0-9A-Fa-f]+:\s+((?:[0-9A-Fa-f]{2}\s*){1,16})", ln)
                if m:
                    hexpart = m.group(1).split("|")[0]
                    toks = hexpart.split()
                    out += bytes(int(t, 16) for t in toks if len(t) == 2)
            off = out.__len__() if False else off + n
            if len(out) < off:
                raise DbgError(f"short dump at {addr+off:#x}: got "
                               f"{len(out)} of {length} bytes", code=3)
    out = bytes(out[:length])
    fnv = fnv1a32(out)
    if ctx.args.output:
        with open(ctx.args.output, "wb") as f:
            f.write(out)
        side = {
            "addr": hex(addr), "len": length, "fnv": f"{fnv:08X}",
            "sha256": hashlib.sha256(out).hexdigest(),
            "ts": time.strftime("%Y-%m-%dT%H:%M:%S"),
            "legacy": ctx.link.legacy,
        }
        with open(ctx.args.output + ".json", "w") as f:
            json.dump(side, f, indent=1)
        print(f"wrote {ctx.args.output}: {length} bytes fnv={fnv:08X}")
    else:
        sys.stdout.buffer.write(out)
    if ctx.args.diff:
        with open(ctx.args.diff, "rb") as f:
            old = f.read()
        if old == out:
            print("diff: identical")
            return 0
        nd = sum(1 for a, b in zip(old, out) if a != b) + abs(len(old) - len(out))
        print(f"diff: {nd} differing bytes (old {len(old)} B vs new {len(out)} B)")
        shown = 0
        for i, (a, b) in enumerate(zip(old, out)):
            if a != b and shown < 64:
                print(f"  @{addr+i:#010x}: {a:02X} -> {b:02X}")
                shown += 1
        return 1
    return 0


def cmd_log(ctx):
    if ctx.args.follow:
        end = time.time() + ctx.args.follow
        link = ctx.link
        while time.time() < end:
            link._fill(0.5)
            while True:
                ln = link._pop_line()
                if ln is None:
                    break
                print(ln, flush=True)
        return 0
    if not ctx.link.legacy:
        lines = ctx.run(f"lg {ctx.args.tail or 64}", timeout=3.0)
        ctx.out(lines)
        return 0
    lines = ctx.run("log", timeout=3.0)
    if ctx.args.tail:
        lines = lines[-ctx.args.tail:]
    ctx.out(lines)
    return 0


def cmd_state(ctx):
    lines = ctx.run("state") if not ctx.link.legacy else ctx.run("i")
    ctx.out(lines)
    return 0


def cmd_tasks(ctx):
    lines = ctx.run("tasks")
    ctx.out(lines)
    return 0


def cmd_heap(ctx):
    lines = ctx.run("heap")
    ctx.out(lines)
    return 0


def cmd_crash(ctx):
    lines = ctx.run("crash")
    ctx.out(lines)
    return 0


def cmd_regs(ctx):
    lines = ctx.run(f"regs {ctx.args.group}", timeout=3.0)
    if ctx.args.json:
        recs = []
        for ln in lines:
            parts = ln.split()
            if len(parts) >= 3 and "=" in parts[2]:
                name, val = parts[1], parts[2].split("=", 1)[1]
                try:
                    v = int(val, 16)
                except ValueError:
                    v = val
                recs.append({"group": parts[0], "name": name,
                             "addr": parts[2].split("=")[0], "value": v})
        print(json.dumps(recs, indent=1))
    elif ctx.args.csv:
        with open(ctx.args.csv, "w") as f:
            f.write("group,name,addr,value\n")
            for ln in lines:
                parts = ln.split()
                if len(parts) >= 3:
                    f.write(",".join(parts[:3]) + "\n")
        print(f"wrote {ctx.args.csv}", file=sys.stderr)
    else:
        ctx.out(lines)
    return 0


def cmd_gpio(ctx):
    lines = ctx.run("gpio", timeout=3.0)
    if ctx.args.csv:
        # expand bank words to per-pin rows: pin n -> bank n>>5, bit n&31
        banks = {}
        for ln in lines:
            d = kv_parse([ln])
            # lines look like: GPIO BANK0 DIR=.. DIN=.. DOUT=..
            m = re.search(r"BANK(\d+)", ln)
            if m:
                banks[int(m.group(1))] = d
        with open(ctx.args.csv, "w") as f:
            f.write("pin,bank,dir,din,dout,pullen,pullsel\n")
            for b, d in sorted(banks.items()):
                def word(k):
                    try:
                        return int(d.get(k, "0"), 16)
                    except ValueError:
                        return 0
                for bit in range(32):
                    pin = b * 32 + bit
                    if pin > 63:
                        break
                    m_ = 1 << bit
                    f.write(f"{pin},{b},{1 if word('DIR') & m_ else 0},"
                            f"{1 if word('DIN') & m_ else 0},"
                            f"{1 if word('DOUT') & m_ else 0},"
                            f"{1 if word('PULLEN') & m_ else 0},"
                            f"{1 if word('PULLSEL') & m_ else 0}\n")
        print(f"wrote {ctx.args.csv}", file=sys.stderr)
    else:
        ctx.out(lines)
    return 0


def cmd_sd(ctx):
    sub = ctx.args.sd_cmd
    if sub == "info":
        lines = ctx.run("sdinfo")
    elif sub == "ls":
        lines = ctx.run("sdls", timeout=5.0)
    elif sub == "read":
        lba = parse_int(ctx.args.lba)
        count = ctx.args.count
        data = bytearray()
        for i in range(count):
            lines = ctx.run(f"sdsec {lba+i:X}", timeout=5.0)
            for ln in lines:
                if ln.startswith("ERR"):
                    raise DbgError(f"sdsec failed: {ln}", code=2)
            for ln in lines:
                m = re.match(r"^[0-9A-Fa-f]+:\s+((?:[0-9A-Fa-f]{2}\s*){1,16})", ln)
                if m:
                    data += bytes(int(t, 16) for t in m.group(1).split()
                                  if len(t) == 2)
        if ctx.args.output:
            with open(ctx.args.output, "wb") as f:
                f.write(data)
            print(f"wrote {ctx.args.output}: {len(data)} bytes "
                  f"fnv={fnv1a32(bytes(data)):08X}")
            return 0
        lines = [f"SDSEC lba={lba:X} bytes={len(data)} fnv={fnv1a32(bytes(data)):08X}"]
    elif sub == "put":
        with open(ctx.args.local, "rb") as f:
            payload = f.read()
        if len(payload) > 16384:
            raise DbgError(f"file too large ({len(payload)} > 16384)", code=2)
        remote = ctx.args.remote or os.path.basename(ctx.args.local)
        ctx.run("sdput reset")
        for off in range(0, len(payload), 20):
            chunk = payload[off:off + 20].hex()
            ctx.run(f"sdput data {chunk}", timeout=5.0)
        lines = ctx.run(f"sdput commit {remote}", timeout=10.0)
    else:
        lines = ctx.run("sd", timeout=10.0)
    ctx.out(lines)
    return 0


def cmd_i2c(ctx):
    sub = ctx.args.i2c_cmd
    if sub == "scan":
        line = f"scanhw {ctx.args.bus}"
        lines = ctx.run(line, timeout=15.0)
    elif sub == "read":
        slv = parse_int(ctx.args.slave)
        reg = parse_int(ctx.args.reg)
        lines = ctx.run(f"i2cr {slv:X} {reg:X} {ctx.args.length:X}", timeout=5.0)
    elif sub == "write":
        if not ctx.args.yes:
            raise DbgError("i2c write requires --yes (can corrupt camera/EEPROM)", code=2)
        slv = parse_int(ctx.args.slave)
        reg = parse_int(ctx.args.reg)
        lines = ctx.run(f"i2cwr {slv:X} {reg:X} {ctx.args.data.upper()}",
                        timeout=5.0, write=True)
    else:
        lines = ctx.run("scan", timeout=10.0)
    ctx.out(lines)
    return 0


def cmd_fm(ctx):
    sub = ctx.args.fm_cmd
    if sub == "init":
        lines = ctx.run("fminit", timeout=5.0)
    elif sub == "status":
        lines = ctx.run("fmstat", timeout=5.0)
    elif sub == "read":
        lines = ctx.run(f"fmr {parse_int(ctx.args.reg):X}", timeout=5.0)
    else:
        if not ctx.args.yes:
            raise DbgError("fm write requires --yes", code=2)
        lines = ctx.run(f"fmw {parse_int(ctx.args.reg):X} "
                        f"{parse_int(ctx.args.value):X}", timeout=5.0, write=True)
    ctx.out(lines)
    return 0


def cmd_bt(ctx):
    sub = ctx.args.bt_cmd
    if sub == "stat":
        lines = ctx.run("btstat")
    elif sub == "init":
        lines = ctx.run("btinit", write=True)
    elif sub == "cmd":
        if not ctx.args.yes:
            raise DbgError("bt cmd requires --yes", code=2)
        op = parse_int(ctx.args.opcode)
        params = ctx.args.params
        lines = ctx.run(f"btcmd {op:04X} {params}", timeout=10.0, write=True)
    elif sub == "event":
        lines = ctx.run("btev", timeout=65.0)
    elif sub == "send":
        if not ctx.args.yes:
            raise DbgError("bt send requires --yes", code=2)
        lines = ctx.run(f"bttx {ctx.args.data.upper()}", timeout=10.0, write=True)
    else:  # recv
        lines = ctx.run(f"btrx {ctx.args.length:X}", timeout=10.0)
    ctx.out(lines)
    return 0


def cmd_tone(ctx):
    lines = ctx.run(f"aud {ctx.args.freq} {ctx.args.dur}",
                    timeout=ctx.args.dur / 1000.0 + 2.0, write=True)
    ctx.out(lines)
    return 0


def cmd_torch(ctx):
    prior = None
    try:
        st = ctx.link.cmd("state")[0]
        d = kv_parse(st)
        if "torch" in d:
            prior = d["torch"]
    except DbgError:
        pass
    val = 1 if ctx.args.state == "on" else 0
    lines = ctx.run(f"torch {val}", timeout=2.0, write=True)
    ctx.out(lines)
    if prior is not None and not ctx.args.keep and prior != str(val):
        try:
            ctx.link.cmd(f"torch {prior}", write=True)
            print(f"(torch restored to {prior})", file=sys.stderr)
        except DbgError:
            pass
    return 0


def cmd_backlight(ctx):
    lines = ctx.run(f"bl {ctx.args.level}", write=True)
    ctx.out(lines)
    return 0


def cmd_keypad(ctx):
    lines = ctx.run(f"kpdwait {ctx.args.ms}", timeout=ctx.args.ms / 1000.0 + 2.0)
    ctx.out(lines)
    return 0


def cmd_smoke(ctx):
    outdir = ctx.args.out or "."
    os.makedirs(outdir, exist_ok=True)
    results = {}
    plan = ([("ver", "ver"), ("diag", "diag"), ("state", "state"),
             ("tasks", "tasks"), ("heap", "heap"), ("wd", "wd"),
             ("stack", "stack"), ("wdt", "wdt")]
            if not ctx.link.legacy else
            [("i", "i"), ("v", "v"), ("k", "k"), ("log", "log")])
    for name, line in plan:
        try:
            lines, _ = ctx.link.cmd(line, timeout=3.0)
            results[name] = lines
            print(f"--- {name} ---")
            for ln in lines:
                print(ln)
        except DbgError as e:
            results[name] = [f"ERROR: {e}"]
            print(f"--- {name} ERROR: {e}", file=sys.stderr)
    with open(os.path.join(outdir, "session.json"), "w") as f:
        json.dump({"ts": time.strftime("%Y-%m-%dT%H:%M:%S"),
                   "legacy": ctx.link.legacy, "results": results}, f, indent=1)
    print(f"wrote {outdir}/session.json", file=sys.stderr)
    return 0


def cmd_fwup(ctx):
    """Upload a GFH image to the device staging buffer and apply it."""
    data = open(ctx.args.image, "rb").read()
    if len(data) < 0x5B4 or data[:4] != b"MMM\x01":
        raise DbgError("not a GFH image (need MMM\\x01 magic)", code=2)
    hdr_len = int.from_bytes(data[0x20:0x24], "little")
    if hdr_len != len(data):
        raise DbgError(f"GFH file_len=0x{hdr_len:x} != file size 0x{len(data):x}",
                       code=2)
    if len(data) > 0x90000:
        raise DbgError("image larger than the 0x90000 staging buffer", code=2)
    if not ctx.args.yes:
        raise DbgError("fwup writes NOR flash; pass --yes", code=2)
    link = ctx.link
    chunk = ctx.args.chunk
    for off in range(0, len(data), chunk):
        part = data[off:off + chunk]
        for attempt in range(3):
            try:
                new_off = link.fw_chunk(off, part, len(data))
                break
            except DbgError as e:
                if attempt == 2:
                    raise
                print(f"chunk {off:06X} attempt {attempt + 1} failed: {e}",
                      file=sys.stderr)
                time.sleep(0.2)
        if new_off != off + len(part):
            raise DbgError(f"chunk ack offset mismatch: {new_off:X}", code=3)
        print(f"uploaded {new_off:06X}/{len(data):06X}", file=sys.stderr)
    fnv = fnv1a32(data)
    if ctx.args.no_apply:
        print(f"staged 0x{len(data):x} bytes (fnv {fnv:08X}); --no-apply, not applying",
              file=sys.stderr)
        return 0
    print(f"applying 0x{len(data):x} bytes (fnv {fnv:08X}); device resets when done",
          file=sys.stderr)
    link._write((f"fwapply {len(data):X} {fnv:08X}").encode() + b"\r\n")
    end = time.time() + 10.0
    while time.time() < end:
        link._fill(min(0.2, max(0.0, end - time.time())))
        ln = link._pop_line()
        if ln is None:
            continue
        print(ln)
        if ln.startswith("FWAPPLY go"):
            return 0
        if ln.startswith("ERR"):
            raise DbgError(f"fwapply refused: {ln}", code=3)
    raise DbgError("timeout waiting for FWAPPLY go", code=3)


def cmd_raw(ctx):
    line = " ".join(ctx.args.line)
    lines = ctx.run(line, timeout=ctx.args.timeout,
                    write=ctx.args.yes)
    ctx.out(lines)
    return 0


def run_batch(ctx, path):
    transcript = []
    with open(path) as f:
        raw_lines = f.read().splitlines()
    for raw in raw_lines:
        line = raw.strip()
        if not line or line.startswith("#"):
            continue
        if line.startswith("sleep "):
            time.sleep(float(line.split()[1]))
            continue
        if line.startswith("pause "):
            input(f"[pause] {line[6:]} (Enter to continue) ")
            continue
        if line.startswith("expect "):
            want = line[7:]
            last = "\n".join(transcript[-1]["lines"]) if transcript else ""
            if want not in last:
                print(f"expect FAILED: {want!r} not in last response",
                      file=sys.stderr)
                return 5
            continue
        if line == "confirm" and not ctx.args.yes:
            ans = input("confirm write batch? [y/N] ")
            if ans.strip().lower() != "y":
                print("aborted", file=sys.stderr)
                return 2
            ctx.args.yes = True
            continue
        argv = shlex.split(line)
        rc = dispatch(ctx, argv, in_batch=True)
        transcript.append({"cmd": line, "rc": rc,
                           "ts": time.time(),
                           "lines": getattr(ctx, "_last_lines", [])})
        if rc != 0 and not ctx.args.keep_going:
            return rc
    if ctx.args.out:
        with open(ctx.args.out, "w") as f:
            for t in transcript:
                f.write(json.dumps(t) + "\n")
    return 0


def cmd_repl(ctx):
    import readline  # noqa: F401  (history/completion if available)
    print("lava_dbg REPL — type host subcommands, or :<device line> for raw. "
          "exit to quit.", file=sys.stderr)
    while True:
        try:
            line = input("lava> ").strip()
        except (EOFError, KeyboardInterrupt):
            print()
            return 0
        if not line or line == "exit":
            continue
        if line.startswith(":"):
            try:
                lines, _ = ctx.link.cmd(line[1:], timeout=5.0,
                                        write=ctx.args.yes)
                for ln in lines:
                    print(ln)
            except DbgError as e:
                print(f"error: {e}", file=sys.stderr)
            continue
        try:
            dispatch(ctx, shlex.split(line), in_batch=False)
        except DbgError as e:
            print(f"error: {e}", file=sys.stderr)
        except SystemExit:
            pass


# --------------------------------------------------------------------------
# dispatch / main
# --------------------------------------------------------------------------

def build_parser():
    p = argparse.ArgumentParser(prog="lava_dbg.py", description=__doc__)
    p.add_argument("--port", default=None)
    p.add_argument("--timeout", type=float, default=2.0)
    p.add_argument("--json", action="store_true")
    p.add_argument("--csv", default=None)
    p.add_argument("--raw", action="store_true", help="show async lines on stdout too")
    p.add_argument("--yes", action="store_true", help="arm write-class commands")
    p.add_argument("--force", action="store_true", help="bypass host denylist (device still enforces)")
    p.add_argument("--allow-sidefx", action="store_true")
    p.add_argument("--keep-going", action="store_true")
    p.add_argument("--out", default=None)
    p.add_argument("--elf", default=None, help="(reserved) ELF for symbol resolution")
    sub = p.add_subparsers(dest="command")

    sub.add_parser("ver")
    sub.add_parser("timesync")
    sub.add_parser("sync-watch")
    sub.add_parser("diag")
    sub.add_parser("tick")
    sub.add_parser("state")
    sub.add_parser("tasks")
    sub.add_parser("heap")
    sub.add_parser("crash")
    r = sub.add_parser("peek"); r.add_argument("addr"); r.add_argument("size", nargs="?", type=int, default=4)
    r = sub.add_parser("rd"); r.add_argument("addr"); r.add_argument("size", nargs="?", type=int, default=4)
    w = sub.add_parser("poke"); w.add_argument("addr"); w.add_argument("value"); w.add_argument("size", nargs="?", type=int, default=4)
    w = sub.add_parser("wr"); w.add_argument("addr"); w.add_argument("value"); w.add_argument("size", nargs="?", type=int, default=4)
    m = sub.add_parser("memdump"); m.add_argument("addr"); m.add_argument("length")
    m.add_argument("-o", "--output", default=None)
    m.add_argument("--bin", action="store_true", dest="binary")
    m.add_argument("--text", action="store_true")
    m.add_argument("--diff", default=None)
    lg = sub.add_parser("log"); lg.add_argument("--tail", type=int, default=0)
    lg.add_argument("--follow", type=float, default=0)
    rg = sub.add_parser("regs"); rg.add_argument("group")
    sub.add_parser("gpio")
    sd = sub.add_parser("sd"); sd_sub = sd.add_subparsers(dest="sd_cmd")
    sd_sub.add_parser("info"); sd_sub.add_parser("ls"); sd_sub.add_parser("init")
    sdr = sd_sub.add_parser("read"); sdr.add_argument("lba"); sdr.add_argument("count", nargs="?", type=int, default=1)
    sdr.add_argument("-o", "--output", default=None)
    sdp = sd_sub.add_parser("put"); sdp.add_argument("local"); sdp.add_argument("remote", nargs="?", default=None)
    i2 = sub.add_parser("i2c"); i2s = i2.add_subparsers(dest="i2c_cmd")
    b = i2s.add_parser("scan"); b.add_argument("--hw", action="store_true"); b.add_argument("--bus", type=int, default=0)
    i2s.add_parser("scanbb")
    rd = i2s.add_parser("read"); rd.add_argument("slave"); rd.add_argument("reg"); rd.add_argument("length", nargs="?", default="2")
    wr = i2s.add_parser("write"); wr.add_argument("slave"); wr.add_argument("reg"); wr.add_argument("data")
    fm = sub.add_parser("fm"); fms = fm.add_subparsers(dest="fm_cmd")
    fms.add_parser("init"); fms.add_parser("status")
    fr = fms.add_parser("read"); fr.add_argument("reg")
    fw = fms.add_parser("write"); fw.add_argument("reg"); fw.add_argument("value")
    bt = sub.add_parser("bt"); bts = bt.add_subparsers(dest="bt_cmd")
    bts.add_parser("stat"); bts.add_parser("init"); bts.add_parser("event")
    bc = bts.add_parser("cmd"); bc.add_argument("opcode"); bc.add_argument("params", nargs="?", default="-")
    bs = bts.add_parser("send"); bs.add_argument("data")
    br = bts.add_parser("recv"); br.add_argument("length", nargs="?", default="16")
    tn = sub.add_parser("tone"); tn.add_argument("freq", type=int); tn.add_argument("dur", type=int)
    tc = sub.add_parser("torch"); tc.add_argument("state", choices=["on", "off"]); tc.add_argument("--keep", action="store_true")
    bl = sub.add_parser("backlight"); bl.add_argument("level", type=int)
    kp = sub.add_parser("keypad"); kp.add_argument("wait", nargs="?", default="5000")
    sm = sub.add_parser("smoke"); sm.add_argument("--out", default=".")
    bat = sub.add_parser("batch"); bat.add_argument("file")
    raw = sub.add_parser("raw"); raw.add_argument("line", nargs="+")
    fu = sub.add_parser("fwup"); fu.add_argument("image")
    fu.add_argument("--chunk", type=lambda v: int(v, 0), default=0x4000)
    fu.add_argument("--no-apply", action="store_true")

    raw.add_argument("--timeout", type=float, default=5.0)
    sub.add_parser("repl")
    return p


PARSER = None


def dispatch(ctx, argv, in_batch=False):
    global PARSER
    if PARSER is None:
        PARSER = build_parser()
    args = PARSER.parse_args(argv)
    # inherit global flags not set by sub-parse (argparse resets them):
    for f in ("json", "csv", "yes", "force", "allow_sidefx", "keep_going", "out", "raw"):
        if getattr(args, f, None) is None:
            setattr(args, f, getattr(ctx.args, f, None))
    ctx.args = args
    cmd = args.command
    if cmd is None:
        PARSER.print_help()
        return 2
    fn = {
        "ver": cmd_ver, "timesync": cmd_timesync, "diag": cmd_diag, "tick": cmd_tick, "state": cmd_state,
        "tasks": cmd_tasks, "heap": cmd_heap, "crash": cmd_crash,
        "peek": cmd_peek, "rd": cmd_peek, "poke": cmd_poke, "wr": cmd_poke,
        "memdump": cmd_memdump, "log": cmd_log, "regs": cmd_regs,
        "gpio": cmd_gpio, "sd": cmd_sd, "i2c": cmd_i2c, "fm": cmd_fm,
        "bt": cmd_bt, "tone": cmd_tone, "torch": cmd_torch,
        "backlight": cmd_backlight, "keypad": cmd_keypad,
        "smoke": cmd_smoke, "raw": cmd_raw, "fwup": cmd_fwup,
    }.get(cmd)
    if cmd == "repl":
        return cmd_repl(ctx)
    if cmd == "batch":
        return run_batch(ctx, args.file)
    if fn is None:
        PARSER.print_help()
        return 2
    return fn(ctx)


def main():
    ap = build_parser()
    args = ap.parse_args(sys.argv[1:])
    if args.command == "sync-watch":
        return run_sync_watch(args)
    link = None
    try:
        port = find_port(args.port)
        link = Link(port, verbose_async=not args.raw)
        link.sync()
        ctx = Ctx(link, args)
        # capture last lines for batch transcripts
        orig_cmd = link.cmd
        def capturing(line, timeout=2.0, write=False):
            lines, rc = orig_cmd(line, timeout=timeout, write=write)
            ctx._last_lines = lines
            return lines, rc
        link.cmd = capturing
        rc = dispatch(ctx, sys.argv[1:], in_batch=False)
        return rc or 0
    except DbgError as e:
        print(f"error: {e}", file=sys.stderr)
        return e.code
    finally:
        if link is not None:
            link.close()


if __name__ == "__main__":
    sys.exit(main())
