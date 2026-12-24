"""Host-tool regressions that run without a connected handset."""
import os
from pathlib import Path
import sys
import tempfile
import threading
import unittest
from unittest.mock import patch

sys.path.insert(0, str(Path(__file__).resolve().parents[1]))

from lava_dbg import DbgError, Link
from lava_flasher import run_streaming_cmd


class DebugLinkTests(unittest.TestCase):
    def bare_link(self):
        link = Link.__new__(Link)
        link.fd = None
        link.usb = None
        link.buf = bytearray()
        link.legacy = False
        link.verbose_async = False
        return link

    def test_missing_serial_port(self):
        with tempfile.TemporaryDirectory() as directory:
            with self.assertRaisesRegex(DbgError, "could not open serial port"):
                Link(str(Path(directory) / "missing"))

    def test_serial_eof(self):
        link = self.bare_link()
        link.fd, peer = os.pipe()
        os.close(peer)
        try:
            with self.assertRaisesRegex(DbgError, "serial stream closed"):
                link._fill(0)
        finally:
            link.close()

    def test_exact_terminator_and_status(self):
        link = self.bare_link()
        link.buf.extend(b"END version rc=0\nEND other rc=0\nERR BUSY\nEND ver rc=-2\n")
        with patch.object(link, "_fill"):
            self.assertEqual(link._read_until_end("ver", 0.1), (["ERR BUSY"], -2))

    def test_retry_status(self):
        link = self.bare_link()
        link.fd = 0
        with (patch.object(link, "_write"), patch.object(link, "sync"),
              patch.object(link, "_read_until_end",
                           side_effect=[([], None), (["ERR BUSY"], -2)]),
              patch("lava_dbg.time.sleep")):
            self.assertEqual(link.cmd("ver"), (["ERR BUSY"], -2))


class FlasherTests(unittest.TestCase):
    def test_cancel_after_output_closes(self):
        cancel = threading.Event()
        command = [
            sys.executable, "-c",
            "import os,time; os.close(1); os.close(2); time.sleep(2)",
        ]
        timer = threading.Timer(0.5, cancel.set)
        timer.start()
        try:
            result = run_streaming_cmd(command, Path.cwd(), lambda _line: None, cancel)
        finally:
            timer.cancel()
            timer.join()
        self.assertEqual(result, 130)


if __name__ == "__main__":
    unittest.main()
