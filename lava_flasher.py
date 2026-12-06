#!/usr/bin/env python3
"""Interactive TUI flasher and RAM loader for the Lava A3 (MediaTek MT6261)."""

from __future__ import annotations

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
FW_RAM = FW_DIR / "build" / "fw_ram.bin"
FW_FLASH = FW_DIR / "build" / "fw_flash_gfh.bin"
STOCK_DUMP = ROOT / "dump.bin"
VERIFY_BIN = ROOT / ".verify_readback.bin"
LAST_FLASH_META = ROOT / ".last_flash_len"

FLASH_SLOT_START = 0x00A000
FLASH_SLOT_END = 0x2B5000
FLASH_SLOT_MAX_LEN = FLASH_SLOT_END - FLASH_SLOT_START  # 0x2AB000 (~2.67 MB)
RAM_LOAD_ADDR = "0x70008800"
DA_LOAD_ADDR = "0x70008000"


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
            return ("brom", "CONNECTED: MediaTek BootROM (0e8d:0003)")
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
    """Ensure the custom firmware image has a valid unsigned GFH header and fits 0x00a000..0x2b5000."""
    if not path.exists():
        return False, f"Missing {path.name}. Run [1] Build first."
    data = path.read_bytes()
    if len(data) < 0x5B4:
        return False, f"{path.name} too small ({len(data)} bytes)."
    if len(data) > FLASH_SLOT_MAX_LEN:
        return False, f"{path.name} ({len(data)} B) exceeds safe slot (0x{FLASH_SLOT_MAX_LEN:x} B)."
    if data[:4] != b"MMM\x01" or data[8:17] != b"FILE_INFO":
        return False, f"{path.name} lacks GFH FILE_INFO header."
    sig_type = data[0x17]
    load_addr, file_len = struct.unpack_from("<II", data, 0x1C)
    if sig_type != 0:
        return False, f"Unexpected sig_type={sig_type} (expected 0)."
    if load_addr != 0x1000A000:
        return False, f"Unexpected load_addr=0x{load_addr:08x} (expected 0x1000a000)."
    if file_len != len(data):
        return False, f"Header file_len (0x{file_len:x}) != actual size (0x{len(data):x})."
    return True, f"Valid GFH image ({len(data)} bytes @ 0x00a000)"


def run_streaming_cmd(
    cmd: list[str],
    cwd: Path,
    log_cb: Callable[[str], None],
    cancel_event: threading.Event,
) -> int:
    """Run a subprocess, streaming stdout/stderr lines to log_cb; supports cancellation."""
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
    assert proc.stdout is not None
    fd = proc.stdout.fileno()
    buf = ""
    while True:
        if cancel_event.is_set():
            try:
                os.killpg(os.getpgid(proc.pid), signal.SIGTERM)
            except ProcessLookupError:
                pass
            log_cb("[!] Cancelled by user.")
            return 130
        rlist, _, _ = select.select([fd], [], [], 0.1)
        if rlist:
            chunk = os.read(fd, 4096).decode("utf-8", errors="replace")
            if not chunk:
                break
            buf += chunk
            while "\n" in buf:
                line, buf = buf.split("\n", 1)
                log_cb(line.rstrip("\r"))
        elif proc.poll() is not None:
            break
    if buf.strip():
        log_cb(buf.rstrip("\r\n"))
    return proc.wait()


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
        if not FW_RAM.exists():
            self.log("Missing fw_ram.bin. Run [1] Build first.")
            return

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
                self.log(f"Saved {out_path.name} ({out_path.stat().st_size} B) SHA256={sha256_file(out_path)[:16]}...")
            else:
                self.log(f"Backup failed (rc={rc}).")

        self.start_task("Full 4 MB Flash Backup", job)

    def act_flash_custom(self) -> None:
        if not self.check_tools():
            return
        if not STOCK_DUMP.exists():
            self.log("BLOCKED: Stock dump.bin not found! Back up stock flash [4] first.")
            return
        ok, msg = validate_flash_image(FW_FLASH)
        if not ok:
            self.log(f"BLOCKED: {msg}")
            return
        if not self.prompt_confirm(f"Flash {FW_FLASH.name} to 0x00A000? ({msg})", "YES"):
            self.log("Flash aborted.")
            return

        size = FW_FLASH.stat().st_size
        LAST_FLASH_META.write_text(str(size))

        def job() -> None:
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
        if not self.check_tools():
            return
        if not STOCK_DUMP.exists() or STOCK_DUMP.stat().st_size != 0x400000:
            self.log("BLOCKED: Valid 4 MB dump.bin not found.")
            return
        if not self.prompt_confirm(f"Restore {label} from dump.bin?", "RESTORE"):
            self.log("Restore aborted.")
            return

        def job() -> None:
            VERIFY_BIN.unlink(missing_ok=True)
            self.log("Connect phone in BROM mode (0e8d:0003) to restore stock...")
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

    def act_clear_log(self) -> None:
        self.logs.clear()
        self.scroll_offset = 0

    def act_quit(self) -> None:
        if self.is_busy():
            self.cancel_event.set()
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
        ok, msg = validate_flash_image(FW_FLASH)
        print(f"mtk_dump={MTK_DUMP.exists()} payload={PAYLOAD_BIN.exists()} fw_ram={FW_RAM.exists()} fw_flash={ok} ({msg})")
        return 0 if (MTK_DUMP.exists() and PAYLOAD_BIN.exists() and FW_RAM.exists() and ok) else 1
    curses.wrapper(lambda stdscr: FlasherTUI(stdscr).run())
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
