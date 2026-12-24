#!/usr/bin/env python3
"""Interactive TUI flasher and RAM loader for the Lava A3 (MediaTek MT6261)."""

from __future__ import annotations

import atexit
import curses
import datetime
import hashlib
import os
import queue
import select
import signal
import struct
import subprocess
import sys
import threading
import time
from pathlib import Path
from typing import Callable, Optional

ROOT = Path(__file__).resolve().parent
MTK_DUMP = ROOT / "mediatek_flash" / "mtk_dump"
PAYLOAD_BIN = ROOT / "mediatek_flash" / "payload" / "payload.bin"
FW_DIR = ROOT / "firmware"
import os as _os
# RAM image for option [2]; override for the scheduler test image:
#   LAVA_RAM_BIN=fw_ram_sched.bin LAVA_RAM_ELF=fw_ram_sched.elf python3 lava_flasher.py
FW_RAM = FW_DIR / "build" / _os.environ.get("LAVA_RAM_BIN", "fw_ram.bin")
FW_RAM_ELF = FW_DIR / "build" / _os.environ.get("LAVA_RAM_ELF", "fw_ram.elf")
FW_FLASH = FW_DIR / "build" / "fw_flash_gfh.bin"
STOCK_DUMP = ROOT / "dump.bin"
VERIFY_BIN = ROOT / ".verify_readback.bin"
LAST_FLASH_META = ROOT / ".last_flash_len"

FLASH_SLOT_START = 0x00A000
FLASH_SLOT_END = 0x1FC000  # matches flash.ld/mk_gfh.py; 0x1FC000..0x200000 is the NOR settings pool (below PSL lock)
FLASH_SLOT_MAX_LEN = FLASH_SLOT_END - FLASH_SLOT_START  # 0x1F2000 (~1.95 MB)
RAM_BASE = 0x70008800
SYSRAM_TOP = 0x7000B000  # verified BROM SYSRAM ceiling (brom.bin 0x0034/0x81ec)
RAM_SIZE = SYSRAM_TOP - RAM_BASE
MIN_STACK_BYTES = 200  # tight SRAM budget; actual high-water mark tracked at runtime
RAM_LOAD_ADDR = "0x70008800"
DA_LOAD_ADDR = "0x70008000"

# Populated by run_streaming_cmd so quit/atexit can stop an in-flight flash.
_ACTIVE_PROC: Optional[subprocess.Popen] = None


def detect_usb_state() -> tuple[str, str]:
    """Poll sysfs USB devices for MediaTek BootROM (0e8d:0003) or Mass Storage (0e8d:0002)."""
    usb_root = Path("/sys/bus/usb/devices")
    if not usb_root.exists():
        return ("unknown", "sysfs unavailable")
    for dev in usb_root.iterdir():
        vid_p = dev / "idVendor"
        pid_p = dev / "idProduct"
        if not (vid_p.exists() and pid_p.exists()):
            continue
        try:
            vid = vid_p.read_text().strip().lower()
            pid = pid_p.read_text().strip().lower()
        except OSError:
            continue
        if vid == "0e8d" and pid == "0003":
            return ("brom", "CONNECTED: MT6261 USB (BROM or custom console, 0e8d:0003)")
        if vid == "0e8d" and pid == "0002":
            return ("mass", "CONNECTED: Stock Mass Storage (0e8d:0002) - power off for BROM")
    return ("none", "DISCONNECTED: Waiting for 0e8d:0003 (unplug/power off, hold 0 or *)")


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        while True:
            chunk = f.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def validate_flash_image(path: Path) -> tuple[bool, str]:
    """Ensure the custom firmware image has a valid unsigned GFH header and fits 0x00a000..0x1fc000."""
    if not path.exists():
        return False, f"Missing {path.name}. Run [1] Build first."
    data = path.read_bytes()
    if len(data) < 0x5B4:
        return False, f"{path.name} too small ({len(data)} bytes)."
    if len(data) > FLASH_SLOT_MAX_LEN:
        return False, f"{path.name} ({len(data)} B) exceeds safe slot (0x{FLASH_SLOT_MAX_LEN:x} B)."
    if data[:4] != b"MMM\x01" or data[8:17] != b"FILE_INFO":
        return False, f"{path.name} lacks GFH FILE_INFO header."
    # FILE_INFO_v1 fields (docs/STOCK_RE.md §2): sig_type u8 @+0x1B,
    # offset @+0x28, jump_offset @+0x30. (+0x17 is file_ver's top byte
    # and +0x28 is `offset` -- both coincide numerically in the stock
    # header, which is why the old check passed by luck.)
    sig_type = data[0x1B]
    load_addr, file_len = struct.unpack_from("<II", data, 0x1C)
    jump_off = struct.unpack_from("<I", data, 0x30)[0]
    if sig_type != 0:
        return False, f"Unexpected sig_type={sig_type} (expected 0)."
    if load_addr != 0x1000A000:
        return False, f"Unexpected load_addr=0x{load_addr:08x} (expected 0x1000a000)."
    if jump_off != 0x5B0:
        return False, f"Unexpected jump_off=0x{jump_off:x} (expected 0x5b0)."
    if file_len != len(data):
        return False, f"Header file_len (0x{file_len:x}) != actual size (0x{len(data):x})."
    entry = struct.unpack_from("<I", data, 0x5B0)[0]
    if (entry & 0x0E000000) != 0x0A000000:
        return False, f"Payload entry 0x{entry:08x} at 0x5b0 is not an ARM branch."
    return True, f"Valid GFH image ({len(data)} bytes @ 0x00a000, entry 0x{entry:08x})"


def elf_symbols(path: Path) -> dict[str, int]:
    """Minimal ELF32 little-endian symbol reader (avoids requiring arm-none-eabi-nm)."""
    try:
        data = path.read_bytes()
    except OSError:
        return {}
    if len(data) < 0x34 or data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        return {}
    shoff = struct.unpack_from("<I", data, 0x20)[0]
    shentsize, shnum = struct.unpack_from("<HH", data, 0x2E)
    if shoff == 0 or shentsize < 0x28 or shnum == 0:
        return {}
    sections = []
    for i in range(shnum):
        off = shoff + i * shentsize
        if off + 0x28 > len(data):
            return {}
        sh_type = struct.unpack_from("<I", data, off + 0x04)[0]
        sh_offset = struct.unpack_from("<I", data, off + 0x10)[0]
        sh_size = struct.unpack_from("<I", data, off + 0x14)[0]
        sh_link = struct.unpack_from("<I", data, off + 0x18)[0]
        sh_entsize = struct.unpack_from("<I", data, off + 0x24)[0]
        sections.append((sh_type, sh_offset, sh_size, sh_link, sh_entsize))

    symbols: dict[str, int] = {}
    for sh_type, sh_offset, sh_size, sh_link, sh_entsize in sections:
        if sh_type != 2 or not (0 < sh_link < len(sections)):  # SHT_SYMTAB
            continue
        str_off, str_size = sections[sh_link][1], sections[sh_link][2]
        strtab = data[str_off:str_off + str_size]
        entsize = sh_entsize or 16
        for off in range(sh_offset, sh_offset + sh_size, entsize):
            if off + 16 > len(data):
                break
            st_name, st_value = struct.unpack_from("<II", data, off)
            name_off = st_name
            end = strtab.find(b"\0", name_off)
            name = strtab[name_off:end].decode("ascii", errors="replace") if end > name_off else ""
            if name:
                symbols[name] = st_value
    return symbols


def validate_fw_ram() -> tuple[bool, str]:
    """Check the RAM image fits SYSRAM and was linked with the verified stack top."""
    if not FW_RAM.exists():
        return False, "fw_ram.bin missing. Run [1] Build first."
    size = FW_RAM.stat().st_size
    if size > RAM_SIZE:
        return False, f"fw_ram.bin (0x{size:x}) exceeds the 10 KB SYSRAM window."
    if not FW_RAM_ELF.exists():
        return False, "fw_ram.elf missing (cannot verify _stack_top). Rebuild with [1]."

    syms = elf_symbols(FW_RAM_ELF)
    if not syms:
        return False, "fw_ram.elf is not a readable ELF32 file. Rebuild with [1]."
    stack_top = syms.get("_stack_top")
    bss_end = syms.get("_bss_end")
    if stack_top is None:
        return False, "fw_ram.elf has no _stack_top symbol. Rebuild with [1]."
    if stack_top > SYSRAM_TOP:
        return False, (f"_stack_top=0x{stack_top:08x} exceeds the verified "
                       f"SYSRAM ceiling 0x{SYSRAM_TOP:08x}. Rebuild with [1].")
    if stack_top < RAM_BASE or stack_top - RAM_BASE < size:
        return False, f"Inconsistent fw_ram.bin size (0x{size:x}) vs _stack_top 0x{stack_top:08x}."
    if bss_end is not None and bss_end > stack_top:
        return False, f"_bss_end=0x{bss_end:08x} overlaps the stack top 0x{stack_top:08x}."
    if bss_end is not None and stack_top - bss_end < MIN_STACK_BYTES:
        return False, (f"Only {stack_top - bss_end} B of stack between "
                       f"_bss_end=0x{bss_end:08x} and 0x{stack_top:08x} "
                       f"(need >= {MIN_STACK_BYTES}).")

    # Mirror the actual `fw_ram.elf` prerequisites. Flash-only app/service
    # edits must not make a valid SRAM image look stale.
    ram_inputs = [
        "boot/start.S", "hal/usb_serial.c", "hal/lcd.c", "hal/torch.c",
        "hal/nor.c", "main.c", "boot/ram.ld", "Makefile",
    ]
    newest_src = max(
        (FW_DIR.joinpath(rel).stat().st_mtime for rel in ram_inputs
         if FW_DIR.joinpath(rel).is_file()),
        default=0.0,
    )
    if newest_src and FW_RAM.stat().st_mtime < newest_src:
        return False, "fw_ram.bin is older than the firmware sources/linker script. Run [1] Build."

    return True, f"fw_ram.bin OK (0x{size:x} B, _stack_top=0x{stack_top:08x})"


def validate_stock_dump(path: Path = STOCK_DUMP) -> tuple[bool, str]:
    """Confirm a 4 MB image is really a Lava A3 dump (boot header + NVRAM tags)."""
    if not path.exists():
        return False, f"{path.name} not found."
    if path.stat().st_size != 0x400000:
        return False, f"{path.name} is {path.stat().st_size} B, expected 4194304 B."
    with path.open("rb") as f:
        f.seek(0x00A000)
        head = f.read(0x24)
        if len(head) < 0x24 or head[:4] != b"MMM\x01" or head[8:17] != b"FILE_INFO":
            return False, f"{path.name} has no main GFH header at 0x00a000."
        load_addr = struct.unpack_from("<I", head, 0x1C)[0]
        if load_addr != 0x1000A000:
            return False, f"{path.name}: GFH load_addr=0x{load_addr:08x}, not this device."

        f.seek(0x2B4800)
        if f.read(8) != b"LAVAMOD2":
            return False, f"{path.name}: missing LAVAMOD2 tag at 0x2b4800."
        f.seek(0x2BDC40)
        if f.read(8) != b"NVD_IMEI":
            return False, f"{path.name}: missing NVD_IMEI tag at 0x2bdc40 (not a full NVRAM dump)."
    return True, f"{path.name} is a Lava A3 4 MB dump"


def kill_proc_tree(proc: Optional[subprocess.Popen]) -> None:
    """Terminate a start_new_session child (and its group) with escalation."""
    if proc is None or proc.poll() is not None:
        return
    for sig in (signal.SIGTERM, signal.SIGKILL):
        try:
            os.killpg(os.getpgid(proc.pid), sig)
        except ProcessLookupError:
            return
        try:
            proc.wait(timeout=3.0)
            return
        except subprocess.TimeoutExpired:
            continue


atexit.register(lambda: kill_proc_tree(_ACTIVE_PROC))


def run_streaming_cmd(
    cmd: list[str],
    cwd: Path,
    log_cb: Callable[[str], None],
    cancel_event: threading.Event,
) -> int:
    """Run a subprocess, streaming stdout/stderr lines to log_cb; supports cancellation."""
    global _ACTIVE_PROC
    log_cb(f"$ {' '.join(cmd)}")
    proc = subprocess.Popen(
        cmd,
        cwd=str(cwd),
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
        start_new_session=True,
    )
    _ACTIVE_PROC = proc
    assert proc.stdout is not None
    fd = proc.stdout.fileno()
    buf = ""
    output_closed = False
    try:
        while True:
            if cancel_event.is_set():
                kill_proc_tree(proc)
                log_cb("[!] Cancelled by user.")
                return 130
            if output_closed:
                if proc.poll() is not None:
                    break
                cancel_event.wait(0.1)
                continue
            rlist, _, _ = select.select([fd], [], [], 0.1)
            if rlist:
                chunk = os.read(fd, 4096).decode("utf-8", errors="replace")
                if not chunk:
                    output_closed = True
                    continue
                buf += chunk
                while "\n" in buf:
                    line, buf = buf.split("\n", 1)
                    log_cb(line.rstrip("\r"))
            elif proc.poll() is not None:
                break
        if buf.strip():
            log_cb(buf.rstrip("\r\n"))
        return proc.wait()
    finally:
        _ACTIVE_PROC = None
        try:
            proc.stdout.close()
        except OSError:
            pass


class FlasherTUI:
    """Curses-based TUI for building, RAM-testing, flashing, and restoring the Lava A3."""

    def __init__(self, stdscr: curses.window) -> None:
        self.stdscr = stdscr
        self.logs: list[str] = [
            "Lava A3 (MT6261) Bare-Metal Flasher ready.",
            "Tip: Always test in RAM [2] before flashing [5].",
        ]
        self.log_q: queue.Queue[str] = queue.Queue()
        self.worker: Optional[threading.Thread] = None
        self.cancel_event = threading.Event()
        self.selected = 0
        self.wait_secs = 30
        self.scroll_offset = 0
        self.menu_items = [
            ("1", "Build Firmware & Payload", self.act_build),
            ("2", "Boot Bare-Metal in RAM (Safe / No Flash)", self.act_boot_ram),
            ("3", "Probe Flash ID (Read-Only)", self.act_flash_id),
            ("4", "Backup Full 4 MB Flash -> timestamped .bin", self.act_backup),
            ("5", "Flash Bare-Metal to 0x00A000 (Verified)", self.act_flash_custom),
            ("6", "Restore Stock Quick (modified sectors from dump.bin)", self.act_restore_slot),
            ("7", "Restore FULL 4 MB Stock from dump.bin (slow)", self.act_restore_full),
            ("8", "Self-Update Running Firmware over USB", self.act_self_update),
            ("9", "Live Version + Short Audio PCM Probe", self.act_live_probe),
            ("c", "Clear Log Pane", self.act_clear_log),
            ("q", "Quit", self.act_quit),
        ]
        self.should_quit = False

    def log(self, msg: str) -> None:
        ts = datetime.datetime.now().strftime("%H:%M:%S")
        self.log_q.put(f"[{ts}] {msg}")

    def drain_logs(self) -> None:
        while True:
            try:
                line = self.log_q.get_nowait()
            except queue.Empty:
                break
            self.logs.append(line)
            if len(self.logs) > 500:
                self.logs = self.logs[-500:]
            self.scroll_offset = 0

    def is_busy(self) -> bool:
        return self.worker is not None and self.worker.is_alive()

    def start_task(self, title: str, fn: Callable[[], None]) -> None:
        if self.is_busy():
            self.log("Task already running. Press 'x' to cancel it first.")
            return
        self.cancel_event.clear()
        self.log(f"--- {title} ---")

        def runner() -> None:
            try:
                fn()
            except Exception as exc:  # noqa: BLE001
                self.log(f"ERROR: {exc}")

        self.worker = threading.Thread(target=runner, daemon=True)
        self.worker.start()

    def prompt_confirm(self, prompt: str, expected: str) -> bool:
        """Read confirmation text via getch() loop (case-insensitive; Esc cancels)."""
        h, w = self.stdscr.getmaxyx()
        box_y = max(1, h // 2 - 2)
        prefix = f"Type '{expected}' + Enter (Esc cancels): "
        buf: list[str] = []
        curses.curs_set(1)
        self.stdscr.nodelay(False)
        try:
            while True:
                self.stdscr.attron(curses.color_pair(4) | curses.A_BOLD)
                self.stdscr.addstr(box_y, 2, (" " * (w - 4))[: w - 4])
                self.stdscr.addstr(box_y + 1, 2, (" " * (w - 4))[: w - 4])
                self.stdscr.addstr(box_y, 3, prompt[: w - 6])
                line = f"{prefix}{''.join(buf)}"
                self.stdscr.addstr(box_y + 1, 3, line[: w - 6])
                self.stdscr.attroff(curses.color_pair(4) | curses.A_BOLD)
                self.stdscr.move(box_y + 1, min(w - 3, 3 + len(line)))
                self.stdscr.refresh()

                ch = self.stdscr.getch()
                if ch in (10, 13, curses.KEY_ENTER):
                    break
                if ch == 27:  # Esc
                    self.log("Confirmation cancelled (Esc).")
                    return False
                if ch in (curses.KEY_BACKSPACE, 127, 8):
                    if buf:
                        buf.pop()
                elif 32 <= ch <= 126 and len(buf) < 32:
                    buf.append(chr(ch))
        finally:
            curses.curs_set(0)
            self.stdscr.nodelay(True)

        ans = "".join(buf).strip().upper()
        if ans == expected.upper():
            return True
        self.log(f"Confirmation mismatch: got '{ans}', expected '{expected}'.")
        return False

    def check_tools(self) -> bool:
        if not MTK_DUMP.exists():
            self.log(f"Missing {MTK_DUMP}. Build mediatek_flash first.")
            return False
        if not PAYLOAD_BIN.exists():
            self.log(f"Missing {PAYLOAD_BIN}. Run [1] Build first.")
            return False
        return True

    def act_build(self) -> None:
        def job() -> None:
            if not MTK_DUMP.exists():
                rc = run_streaming_cmd(["make", "-C", str(ROOT / "mediatek_flash")], ROOT, self.log, self.cancel_event)
                if rc != 0:
                    self.log(f"mtk_dump build failed (rc={rc})")
                    return
            rc = run_streaming_cmd(
                [
                    "make",
                    "-C",
                    str(ROOT / "mediatek_flash" / "payload"),
                    "TOOLCHAIN=arm-none-eabi",
                    "EXTRA_CFLAGS=-fno-jump-tables",
                ],
                ROOT,
                self.log,
                self.cancel_event,
            )
            if rc != 0:
                self.log(f"payload.bin build failed (rc={rc})")
                return
            rc = run_streaming_cmd(["make", "-C", str(FW_DIR)], ROOT, self.log, self.cancel_event)
            if rc == 0:
                self.log("Build complete: payload.bin, fw_ram.bin, fw_flash_gfh.bin")
            else:
                self.log(f"Firmware build failed (rc={rc})")

        self.start_task("Building payload & firmware", job)

    def act_boot_ram(self) -> None:
        if not MTK_DUMP.exists():
            self.log("Missing mtk_dump. Run [1] Build first.")
            return
        ok, msg = validate_fw_ram()
        if not ok:
            self.log(f"BLOCKED: {msg}")
            return
        self.log(msg)

        def job() -> None:
            self.log("Plug phone in (with battery: power off + hold 0 or * while plugging USB)...")
            rc = run_streaming_cmd(
                [
                    str(MTK_DUMP),
                    "--wait",
                    str(self.wait_secs),
                    "connect",
                    "simple_da",
                    str(FW_RAM),
                    RAM_LOAD_ADDR,
                ],
                ROOT,
                self.log,
                self.cancel_event,
            )
            if rc == 0:
                self.log("fw_ram.bin uploaded and jumped! Check the phone screen.")
            else:
                self.log(f"RAM boot failed (rc={rc}).")

        self.start_task("RAM-only Boot (No Flash Writes)", job)

    def act_flash_id(self) -> None:
        if not self.check_tools():
            return

        def job() -> None:
            self.log("Connect phone in BROM mode (0e8d:0003)...")
            rc = run_streaming_cmd(
                [
                    str(MTK_DUMP),
                    "--wait",
                    str(self.wait_secs),
                    "connect",
                    "simple_da",
                    str(PAYLOAD_BIN),
                    DA_LOAD_ADDR,
                    "flash_id",
                ],
                ROOT,
                self.log,
                self.cancel_event,
            )
            self.log("flash_id complete." if rc == 0 else f"flash_id failed (rc={rc}).")

        self.start_task("Probe SPI Flash ID", job)

    def act_backup(self) -> None:
        if not MTK_DUMP.exists():
            self.log("Missing mtk_dump. Run [1] Build first.")
            return
        ts = datetime.datetime.now().strftime("%Y%m%d_%H%M%S")
        out_path = ROOT / f"dump_{ts}.bin"

        def job() -> None:
            self.log(f"Backing up 4 MB flash to {out_path.name}...")
            rc = run_streaming_cmd(
                [
                    str(MTK_DUMP),
                    "--wait",
                    str(self.wait_secs),
                    "connect",
                    "show_flash",
                    "1",
                    "read32",
                    "0",
                    "0x400000",
                    str(out_path),
                ],
                ROOT,
                self.log,
                self.cancel_event,
            )
            if rc == 0 and out_path.exists():
                size = out_path.stat().st_size
                if size != 0x400000:
                    self.log(f"ERROR: {out_path.name} is {size} B, expected 4194304. "
                             "The transfer was truncated; do NOT use this as a restore image.")
                else:
                    ok, msg = validate_stock_dump(out_path)
                    digest = sha256_file(out_path)
                    self.log(f"Saved {out_path.name} (4194304 B) SHA256={digest}")
                    self.log(f"Backup check: {msg}" if ok else f"WARNING: {msg}")
            else:
                self.log(f"Backup failed (rc={rc}).")

        self.start_task("Full 4 MB Flash Backup", job)

    def act_flash_custom(self) -> None:
        if self.is_busy():
            self.log("Task already running. Press 'x' to cancel it first.")
            return
        if not self.check_tools():
            return
        dump_ok, dump_msg = validate_stock_dump()
        if not dump_ok:
            self.log(f"BLOCKED: {dump_msg} Keep a valid 4 MB dump.bin before flashing.")
            return
        ok, msg = validate_flash_image(FW_FLASH)
        if not ok:
            self.log(f"BLOCKED: {msg}")
            return
        if not self.prompt_confirm(f"Flash {FW_FLASH.name} to 0x00A000? ({msg})", "YES"):
            self.log("Flash aborted.")
            return

        size = FW_FLASH.stat().st_size

        def job() -> None:
            # Record the attempted length so [6] restores the right slot even
            # if this write is interrupted partway through.
            LAST_FLASH_META.write_text(str(size))
            VERIFY_BIN.unlink(missing_ok=True)
            self.log("Connect phone in BROM mode (0e8d:0003) to flash & verify...")
            rc = run_streaming_cmd(
                [
                    str(MTK_DUMP),
                    "--wait",
                    str(self.wait_secs),
                    "connect",
                    "simple_da",
                    str(PAYLOAD_BIN),
                    DA_LOAD_ADDR,
                    "write_flash",
                    hex(FLASH_SLOT_START),
                    "0",
                    "0",
                    str(FW_FLASH),
                    "read_flash",
                    hex(FLASH_SLOT_START),
                    hex(size),
                    str(VERIFY_BIN),
                ],
                ROOT,
                self.log,
                self.cancel_event,
            )
            if rc != 0 or not VERIFY_BIN.exists():
                self.log(f"Flash command failed (rc={rc}).")
                return
            if VERIFY_BIN.read_bytes() == FW_FLASH.read_bytes():
                VERIFY_BIN.unlink(missing_ok=True)
                self.log("SUCCESS: Flash & byte-for-byte readback verify PASSED! Unplug and power on.")
            else:
                self.log("ERROR: Readback verification MISMATCH! Check flash protection or retry.")

        self.start_task("Flash Custom Bare-Metal (0x00A000)", job)

    def _restore_range(self, addr: int, size: int, label: str) -> None:
        if self.is_busy():
            self.log("Task already running. Press 'x' to cancel it first.")
            return
        if not self.check_tools():
            return
        ok, msg = validate_stock_dump()
        if not ok:
            self.log(f"BLOCKED: {msg}")
            return
        if not self.prompt_confirm(f"Restore {label} from dump.bin? ({msg})", "RESTORE"):
            self.log("Restore aborted.")
            return

        def job() -> None:
            VERIFY_BIN.unlink(missing_ok=True)
            self.log("Connect phone in BROM mode (0e8d:0003) to restore stock...")
            # dump.bin is a full 4 MB image starting at flash address 0, so the
            # desired flash address is also the correct file offset.
            rc = run_streaming_cmd(
                [
                    str(MTK_DUMP),
                    "--wait",
                    str(self.wait_secs),
                    "connect",
                    "simple_da",
                    str(PAYLOAD_BIN),
                    DA_LOAD_ADDR,
                    "write_flash",
                    hex(addr),
                    hex(addr),
                    hex(size),
                    str(STOCK_DUMP),
                    "read_flash",
                    hex(addr),
                    hex(size),
                    str(VERIFY_BIN),
                ],
                ROOT,
                self.log,
                self.cancel_event,
            )
            if rc != 0 or not VERIFY_BIN.exists():
                self.log(f"Restore failed (rc={rc}).")
                return
            expected = STOCK_DUMP.read_bytes()[addr : addr + size]
            if VERIFY_BIN.read_bytes() == expected:
                VERIFY_BIN.unlink(missing_ok=True)
                self.log(f"SUCCESS: Restored {label} and verified byte-for-byte!")
            else:
                self.log("ERROR: Restore readback MISMATCH!")

        self.start_task(f"Restore Stock ({label})", job)

    def act_restore_slot(self) -> None:
        restore_len = 0x10000
        if LAST_FLASH_META.exists():
            try:
                last_sz = int(LAST_FLASH_META.read_text().strip())
                # Round up to 4KB sector boundary, min 16KB
                restore_len = max(0x4000, ((last_sz + 0xFFF) // 0x1000) * 0x1000)
                restore_len = min(restore_len, FLASH_SLOT_MAX_LEN)
            except ValueError:
                pass
        self._restore_range(FLASH_SLOT_START, restore_len, f"0x00A000..0x{FLASH_SLOT_START + restore_len:06X}")

    def act_restore_full(self) -> None:
        self._restore_range(0x000000, 0x400000, "FULL 4 MB (0x000000..0x400000)")

    def _dbg_cmd(self, *args: str) -> list[str]:
        """Run lava_dbg.py, preferring CDC tty with direct USB fallback."""
        return [sys.executable, str(ROOT / "lava_dbg.py"), *args]

    def act_self_update(self) -> None:
        ok, msg = validate_flash_image(FW_FLASH)
        if not ok:
            self.log(f"BLOCKED: {msg}")
            return
        if not self.prompt_confirm(
            f"Self-update {FW_FLASH.name} from running custom firmware? {msg}",
            "UPDATE",
        ):
            self.log("Self-update aborted.")
            return

        def job() -> None:
            self.log("Connect the running custom firmware over USB; do not unplug during apply.")
            rc = run_streaming_cmd(
                self._dbg_cmd("--yes", "fwup", str(FW_FLASH)),
                ROOT,
                self.log,
                self.cancel_event,
            )
            if rc == 0:
                self.log("Self-update accepted; wait for the phone to reboot before reconnecting.")
            else:
                self.log(f"Self-update failed (rc={rc}).")

        self.start_task("Self-Update Running Firmware", job)

    def act_live_probe(self) -> None:
        def job() -> None:
            self.log("Reading running firmware version over USB...")
            rc = run_streaming_cmd(
                self._dbg_cmd("ver"), ROOT, self.log, self.cancel_event
            )
            if rc != 0:
                self.log(f"Version query failed (rc={rc}); audio probe skipped.")
                return
            self.log("Playing a 440 Hz, 500 ms PCM probe; observe the speaker and start state.")
            rc = run_streaming_cmd(
                self._dbg_cmd("--yes", "raw", "audsine", "440", "500"),
                ROOT,
                self.log,
                self.cancel_event,
            )
            self.log("Audio probe complete." if rc == 0 else f"Audio probe failed (rc={rc}).")

        self.start_task("Live Device + Audio Probe", job)

    def act_clear_log(self) -> None:
        self.logs.clear()
        self.scroll_offset = 0

    def act_quit(self) -> None:
        worker = self.worker
        if worker is not None and worker.is_alive():
            self.log("Cancelling the running task before exit...")
            self.cancel_event.set()
            worker.join(timeout=12.0)
            if worker.is_alive():
                # Last resort: make sure the BROM/DA child cannot keep writing.
                kill_proc_tree(_ACTIVE_PROC)
                worker.join(timeout=3.0)
            if worker.is_alive():
                self.log("WARNING: task did not stop cleanly; forcing exit.")
            else:
                self.log("Task stopped.")
        self.should_quit = True

    def draw(self) -> None:
        self.drain_logs()
        self.stdscr.erase()
        h, w = self.stdscr.getmaxyx()
        if h < 16 or w < 50:
            self.stdscr.addstr(0, 0, "Terminal too small (need >= 50x16)")
            self.stdscr.refresh()
            return

        usb_kind, usb_text = detect_usb_state()
        usb_color = 2 if usb_kind == "brom" else (3 if usb_kind == "mass" else 5)

        # Header
        self.stdscr.attron(curses.color_pair(1) | curses.A_BOLD)
        title = f" Lava A3 (MT6261) Bare-Metal Flasher | Wait: {self.wait_secs}s (+/-) "
        self.stdscr.addstr(0, 0, title.ljust(w)[:w])
        self.stdscr.attroff(curses.color_pair(1) | curses.A_BOLD)

        # USB & file status bar
        self.stdscr.attron(curses.color_pair(usb_color) | curses.A_BOLD)
        self.stdscr.addstr(1, 1, usb_text[: w - 2])
        self.stdscr.attroff(curses.color_pair(usb_color) | curses.A_BOLD)

        ram_ok = "OK" if FW_RAM.exists() else "MISSING"
        fl_ok = "OK" if FW_FLASH.exists() else "MISSING"
        bk_ok = "OK" if STOCK_DUMP.exists() else "MISSING"
        pl_ok = "OK" if PAYLOAD_BIN.exists() else "MISSING"
        status = f"Files: payload[{pl_ok}] fw_ram[{ram_ok}] fw_flash[{fl_ok}] dump.bin[{bk_ok}]"
        self.stdscr.addstr(2, 1, status[: w - 2])

        # Menu
        self.stdscr.hline(3, 0, curses.ACS_HLINE, w)
        for idx, (key, label, _) in enumerate(self.menu_items):
            y = 4 + idx
            line = f" [{key}] {label}"
            if idx == self.selected:
                self.stdscr.attron(curses.A_REVERSE | curses.A_BOLD)
                self.stdscr.addstr(y, 1, line.ljust(w - 2)[: w - 2])
                self.stdscr.attroff(curses.A_REVERSE | curses.A_BOLD)
            else:
                self.stdscr.addstr(y, 1, line[: w - 2])

        log_top = 4 + len(self.menu_items) + 1
        self.stdscr.hline(log_top - 1, 0, curses.ACS_HLINE, w)
        busy_tag = " [RUNNING - press 'x' to cancel]" if self.is_busy() else " [Arrows/Enter or hotkey | PgUp/PgDn scroll]"
        self.stdscr.attron(curses.A_BOLD)
        self.stdscr.addstr(log_top - 1, 2, f"Output{busy_tag}"[: w - 4])
        self.stdscr.attroff(curses.A_BOLD)

        log_rows = max(1, h - log_top - 1)
        total = len(self.logs)
        end_idx = max(0, total - self.scroll_offset)
        start_idx = max(0, end_idx - log_rows)
        for row_i, line in enumerate(self.logs[start_idx:end_idx]):
            self.stdscr.addstr(log_top + row_i, 1, line[: w - 2])

        self.stdscr.refresh()

    def run(self) -> None:
        curses.curs_set(0)
        curses.start_color()
        curses.use_default_colors()
        curses.init_pair(1, curses.COLOR_WHITE, curses.COLOR_BLUE)
        curses.init_pair(2, curses.COLOR_GREEN, -1)
        curses.init_pair(3, curses.COLOR_YELLOW, -1)
        curses.init_pair(4, curses.COLOR_WHITE, curses.COLOR_RED)
        curses.init_pair(5, curses.COLOR_CYAN, -1)

        self.stdscr.nodelay(True)
        self.stdscr.keypad(True)

        while not self.should_quit:
            self.draw()
            ch = self.stdscr.getch()
            if ch == -1:
                time.sleep(0.08)
                continue
            if ch == curses.KEY_UP:
                self.selected = (self.selected - 1) % len(self.menu_items)
            elif ch == curses.KEY_DOWN:
                self.selected = (self.selected + 1) % len(self.menu_items)
            elif ch in (curses.KEY_ENTER, 10, 13):
                self.menu_items[self.selected][2]()
            elif ch == curses.KEY_PPAGE:
                self.scroll_offset = min(len(self.logs), self.scroll_offset + 5)
            elif ch == curses.KEY_NPAGE:
                self.scroll_offset = max(0, self.scroll_offset - 5)
            elif ch in (ord("+"), ord("=")):
                self.wait_secs = min(120, self.wait_secs + 10)
            elif ch == ord("-"):
                self.wait_secs = max(5, self.wait_secs - 5)
            elif ch == ord("x") and self.is_busy():
                self.cancel_event.set()
            elif 0 <= ch <= 255:
                key = chr(ch)
                for idx, (mkey, _, fn) in enumerate(self.menu_items):
                    if key == mkey:
                        self.selected = idx
                        fn()
                        break


def main() -> int:
    if "--check" in sys.argv:
        dump_ok, dump_msg = validate_stock_dump()
        ram_ok, ram_msg = validate_fw_ram()
        flash_ok, flash_msg = validate_flash_image(FW_FLASH)
        tools_ok = MTK_DUMP.exists() and PAYLOAD_BIN.exists()
        print(f"mtk_dump={MTK_DUMP.exists()} payload={PAYLOAD_BIN.exists()}")
        print(f"fw_ram={ram_ok} ({ram_msg})")
        print(f"fw_flash={flash_ok} ({flash_msg})")
        print(f"dump.bin={dump_ok} ({dump_msg})")
        return 0 if (tools_ok and ram_ok and flash_ok and dump_ok) else 1
    curses.wrapper(lambda stdscr: FlasherTUI(stdscr).run())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
