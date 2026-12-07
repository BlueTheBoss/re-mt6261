#!/usr/bin/env python3
"""
Interactive USB console for Lava A3 bare-metal firmware (MT6261 EP1 CDC/Bulk).
Waits for 0e8d:0003 after mtk_dump jumps to fw_ram.bin (or /dev/ttyACM*/ttyUSB*).
"""

import ctypes
import glob
import os
import select
import sys
import termios
import time
import tty

VID = 0x0E8D
PID = 0x0003


class _EndpointDesc(ctypes.Structure):
    _fields_ = [
        ("bLength", ctypes.c_uint8),
        ("bDescriptorType", ctypes.c_uint8),
        ("bEndpointAddress", ctypes.c_uint8),
        ("bmAttributes", ctypes.c_uint8),
        ("wMaxPacketSize", ctypes.c_uint16),
        ("bInterval", ctypes.c_uint8),
        ("bRefresh", ctypes.c_uint8),
        ("bSynchAddress", ctypes.c_uint8),
        ("extra", ctypes.POINTER(ctypes.c_uint8)),
        ("extra_length", ctypes.c_int),
    ]


class _InterfaceDesc(ctypes.Structure):
    _fields_ = [
        ("bLength", ctypes.c_uint8),
        ("bDescriptorType", ctypes.c_uint8),
        ("bInterfaceNumber", ctypes.c_uint8),
        ("bAlternateSetting", ctypes.c_uint8),
        ("bNumEndpoints", ctypes.c_uint8),
        ("bInterfaceClass", ctypes.c_uint8),
        ("bInterfaceSubClass", ctypes.c_uint8),
        ("bInterfaceProtocol", ctypes.c_uint8),
        ("iInterface", ctypes.c_uint8),
        ("endpoint", ctypes.POINTER(_EndpointDesc)),
        ("extra", ctypes.POINTER(ctypes.c_uint8)),
        ("extra_length", ctypes.c_int),
    ]


class _Interface(ctypes.Structure):
    _fields_ = [
        ("altsetting", ctypes.POINTER(_InterfaceDesc)),
        ("num_altsetting", ctypes.c_int),
    ]


class _ConfigDesc(ctypes.Structure):
    _fields_ = [
        ("bLength", ctypes.c_uint8),
        ("bDescriptorType", ctypes.c_uint8),
        ("wTotalLength", ctypes.c_uint16),
        ("bNumInterfaces", ctypes.c_uint8),
        ("bConfigurationValue", ctypes.c_uint8),
        ("iConfiguration", ctypes.c_uint8),
        ("bmAttributes", ctypes.c_uint8),
        ("MaxPower", ctypes.c_uint8),
        ("interface", ctypes.POINTER(_Interface)),
        ("extra", ctypes.POINTER(ctypes.c_uint8)),
        ("extra_length", ctypes.c_int),
    ]


def _load_libusb():
    lib = ctypes.CDLL("libusb-1.0.so.0")

    lib.libusb_init.argtypes = [ctypes.POINTER(ctypes.c_void_p)]
    lib.libusb_init.restype = ctypes.c_int

    lib.libusb_exit.argtypes = [ctypes.c_void_p]
    lib.libusb_exit.restype = None

    lib.libusb_open_device_with_vid_pid.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint16,
        ctypes.c_uint16,
    ]
    lib.libusb_open_device_with_vid_pid.restype = ctypes.c_void_p

    lib.libusb_close.argtypes = [ctypes.c_void_p]
    lib.libusb_close.restype = None

    lib.libusb_get_device.argtypes = [ctypes.c_void_p]
    lib.libusb_get_device.restype = ctypes.c_void_p

    lib.libusb_get_active_config_descriptor.argtypes = [
        ctypes.c_void_p,
        ctypes.POINTER(ctypes.POINTER(_ConfigDesc)),
    ]
    lib.libusb_get_active_config_descriptor.restype = ctypes.c_int

    lib.libusb_free_config_descriptor.argtypes = [ctypes.POINTER(_ConfigDesc)]
    lib.libusb_free_config_descriptor.restype = None

    lib.libusb_kernel_driver_active.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_kernel_driver_active.restype = ctypes.c_int

    lib.libusb_detach_kernel_driver.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_detach_kernel_driver.restype = ctypes.c_int

    lib.libusb_claim_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_claim_interface.restype = ctypes.c_int

    lib.libusb_release_interface.argtypes = [ctypes.c_void_p, ctypes.c_int]
    lib.libusb_release_interface.restype = ctypes.c_int

    lib.libusb_bulk_transfer.argtypes = [
        ctypes.c_void_p,
        ctypes.c_uint8,
        ctypes.POINTER(ctypes.c_ubyte),
        ctypes.c_int,
        ctypes.POINTER(ctypes.c_int),
        ctypes.c_uint,
    ]
    lib.libusb_bulk_transfer.restype = ctypes.c_int

    lib.libusb_strerror.argtypes = [ctypes.c_int]
    lib.libusb_strerror.restype = ctypes.c_char_p
    return lib


class UsbGone(Exception):
    """The device vanished (physical unplug) or the pipe was reset."""


class LibUSBConsole:
    """Direct libusb-1.0 bulk EP IN/OUT console using active config descriptors."""

    LIBUSB_ENDPOINT_DIR_MASK = 0x80
    LIBUSB_TRANSFER_TYPE_MASK = 0x03
    LIBUSB_TRANSFER_TYPE_BULK = 2
    LIBUSB_ERROR_TIMEOUT = -7
    LIBUSB_ERROR_NO_DEVICE = -4
    LIBUSB_ERROR_IO = -1
    LIBUSB_ERROR_PIPE = -9
    LIBUSB_ERROR_NOT_FOUND = -5

    def __init__(self):
        self.lib = _load_libusb()
        self.ctx = ctypes.c_void_p()
        rc = self.lib.libusb_init(ctypes.byref(self.ctx))
        if rc != 0:
            raise RuntimeError(f"libusb_init failed: {rc}")
        self.handle = None
        self.iface = None
        self.ep_in = None
        self.ep_out = None

    def connect(self, only_when_detached=True):
        self.close()
        self.handle = self.lib.libusb_open_device_with_vid_pid(self.ctx, VID, PID)
        if not self.handle:
            return False

        dev = self.lib.libusb_get_device(self.handle)
        if not dev:
            self.close()
            return False

        cfg_ptr = ctypes.POINTER(_ConfigDesc)()
        rc = self.lib.libusb_get_active_config_descriptor(dev, ctypes.byref(cfg_ptr))
        if rc != 0:
            self.close()
            raise RuntimeError(f"libusb_get_active_config_descriptor failed: {rc}")

        try:
            cfg = cfg_ptr.contents
            for i in range(cfg.bNumInterfaces):
                iface = cfg.interface[i]
                if iface.num_altsetting < 1:
                    continue
                alt = iface.altsetting[0]
                in_ep = None
                out_ep = None
                for j in range(alt.bNumEndpoints):
                    ep = alt.endpoint[j]
                    if (ep.bmAttributes & self.LIBUSB_TRANSFER_TYPE_MASK) != self.LIBUSB_TRANSFER_TYPE_BULK:
                        continue
                    if ep.bEndpointAddress & self.LIBUSB_ENDPOINT_DIR_MASK:
                        in_ep = ep.bEndpointAddress
                    else:
                        out_ep = ep.bEndpointAddress
                if in_ep is not None and out_ep is not None:
                    self.iface = int(alt.bInterfaceNumber)
                    self.ep_in = int(in_ep)
                    self.ep_out = int(out_ep)
                    break
        finally:
            self.lib.libusb_free_config_descriptor(cfg_ptr)

        if self.iface is None:
            self.close()
            return False

        drv_active = self.lib.libusb_kernel_driver_active(self.handle, self.iface)
        if drv_active == 1:
            if only_when_detached:
                # BROM just enumerated with option/cdc_acm; wait for mtk_dump [2] to upload fw_ram.bin
                self.close()
                return False
            # Replug: Linux re-bound cdc_acm to the fresh device. Take it back so the
            # console reattaches instead of waiting forever for a detached interface.
            rc = self.lib.libusb_detach_kernel_driver(self.handle, self.iface)
            if rc not in (0, self.LIBUSB_ERROR_NOT_FOUND):
                self.close()
                return False

        rc = self.lib.libusb_claim_interface(self.handle, self.iface)
        if rc != 0:
            self.close()
            return False
        return True

    def read(self, max_len=256, timeout_ms=25):
        buf = (ctypes.c_ubyte * max_len)()
        xfer = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(
            self.handle,
            self.ep_in,
            buf,
            max_len,
            ctypes.byref(xfer),
            timeout_ms,
        )
        if rc in (0, self.LIBUSB_ERROR_TIMEOUT) and xfer.value > 0:
            return bytes(buf[: xfer.value])
        if rc in (self.LIBUSB_ERROR_NO_DEVICE, self.LIBUSB_ERROR_PIPE,
                  self.LIBUSB_ERROR_IO):
            raise UsbGone(self.lib.libusb_strerror(rc))
        if rc != 0 and rc != self.LIBUSB_ERROR_TIMEOUT:
            raise IOError(f"USB read error {rc}")
        return b""

    def write(self, data):
        buf = (ctypes.c_ubyte * len(data)).from_buffer_copy(data)
        xfer = ctypes.c_int(0)
        rc = self.lib.libusb_bulk_transfer(
            self.handle,
            self.ep_out,
            buf,
            len(data),
            ctypes.byref(xfer),
            500,
        )
        if rc in (self.LIBUSB_ERROR_NO_DEVICE, self.LIBUSB_ERROR_PIPE,
                  self.LIBUSB_ERROR_IO):
            raise UsbGone(self.lib.libusb_strerror(rc))
        if rc != 0:
            raise IOError(f"USB write error {rc}")
        return xfer.value

    def close(self):
        if self.handle:
            try:
                if self.iface is not None:
                    self.lib.libusb_release_interface(self.handle, self.iface)
                    self.iface = None
            except Exception:
                pass
            try:
                self.lib.libusb_close(self.handle)
            except Exception:
                pass
            self.handle = None
        self.ep_in = None
        self.ep_out = None

    def shutdown(self):
        self.close()
        if self.ctx:
            self.lib.libusb_exit(self.ctx)
            self.ctx = None


def run_libusb(con):
    print(
        f"Connected to BareOS USB console (0e8d:0003 iface {con.iface}, "
        f"IN=0x{con.ep_in:02x} OUT=0x{con.ep_out:02x})."
    )
    print("Type commands (i/I/b/l/k/d/r/g/w) and Enter. Press Ctrl-] to quit.\r\n")
    time.sleep(0.15)
    con.write(b"i\r\n")
    fd = sys.stdin.fileno()
    old_tty = termios.tcgetattr(fd)
    try:
        tty.setraw(fd)
        while True:
            try:
                data = con.read(256, 25)
            except UsbGone:
                print("\r\n[USB unplugged - waiting for the device to come back]\r\n")
                return True
            if data:
                os.write(sys.stdout.fileno(), data)
            r, _, _ = select.select([fd], [], [], 0.005)
            if r:
                ch = os.read(fd, 64)
                if b"\x1d" in ch:
                    # Forward anything typed before Ctrl-] instead of dropping it.
                    before = ch.split(b"\x1d", 1)[0]
                    if before:
                        con.write(before)
                    break
                con.write(ch)
    finally:
        termios.tcsetattr(fd, termios.TCSADRAIN, old_tty)
        con.close()
    return False   # Ctrl-] means "quit for real"


def main():
    force_detach = "--detach" in sys.argv
    if "--help" in sys.argv or "-h" in sys.argv:
        print("Usage: python3 serial_mon.py [--detach]")
        print("Waits for mtk_dump [2] to detach kernel driver and boot fw_ram.bin,")
        print("then attaches to Lava A3 USB EP1 console (0e8d:0003).")
        print("Reattaches automatically after an unplug/replug.")
        print("Pass --detach to take the interface from cdc_acm on the first attach too.")
        return 0

    print("Waiting for fw_ram.bin USB console (run [2] RAM-only Boot in lava_flasher.py)...")
    print("(Won't touch /dev/ttyUSB0 while BROM/mtk_dump owns it; Ctrl-C to abort)")
    con = LibUSBConsole()
    ever_attached = False
    try:
        while True:
            try:
                # First attach waits for mtk_dump to release the interface; after a
                # replug the kernel re-binds cdc_acm, so take it back ourselves.
                if con.connect(only_when_detached=not (force_detach or ever_attached)):
                    if not force_detach and not ever_attached:
                        # mtk_dump is still holding the interface; retry shortly.
                        con.close()
                        time.sleep(0.35)
                        continue
                    ever_attached = True
                    reconnect = run_libusb(con)
                    if not reconnect:
                        break
                else:
                    time.sleep(0.05)
            except UsbGone as e:
                print(f"\r\nUSB session ended ({e}); waiting for replug...")
                con.close()
            except KeyboardInterrupt:
                break
            except Exception as e:
                print(f"\r\nUSB session ended ({e}); waiting...")
                con.close()
                time.sleep(0.2)
    except KeyboardInterrupt:
        pass
    finally:
        try:
            con.shutdown()
        except Exception:
            pass
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
