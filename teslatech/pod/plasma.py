"""The pod's plasma sign: the 128x32 dots render.plasma() draws, sent to the
sign on its serial port. Two kinds of sign:

    bitmap  the Tesla pods' own sign: whole rows of dots, as Red Planet 4
            drives it - 1B 47 00 once, then 1B 50 x y 00 10 01 and 16 bytes
            a row (the high bit leftmost)
    rects   an rp2040-plasma board (firmware/rp2040-plasma, USB 1209:0004):
            1B 40 clears it, 1B 78 1 x0 y0 x1 y1 lights a run of dots

[plasma] port = auto (an rp2040-plasma board if one is plugged in, else
none), COMn, or 0 for no sign; kind = auto | bitmap | rects; baud = 9600.
Only rows that changed are sent. The games drive the sign themselves, so
the port is let go (release()) before a game starts and taken back after.
"""
import ctypes
import logging
import threading
from ctypes import wintypes

from ..common import sysinfo

log = logging.getLogger("plasma")
kernel32 = ctypes.windll.kernel32
kernel32.CreateFileW.restype = wintypes.HANDLE
kernel32.CreateFileW.argtypes = [wintypes.LPCWSTR, wintypes.DWORD, wintypes.DWORD, ctypes.c_void_p,
                                 wintypes.DWORD, wintypes.DWORD, wintypes.HANDLE]
kernel32.WriteFile.argtypes = [wintypes.HANDLE, ctypes.c_void_p, wintypes.DWORD, ctypes.POINTER(wintypes.DWORD),
                               ctypes.c_void_p]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]
kernel32.BuildCommDCBW.argtypes = [wintypes.LPCWSTR, ctypes.c_void_p]
kernel32.GetCommState.argtypes = kernel32.SetCommState.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
kernel32.SetCommTimeouts.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
INVALID = wintypes.HANDLE(-1).value
PLASMA_ID = (0x1209, 0x0004)


class COMMTIMEOUTS(ctypes.Structure):
    _fields_ = [(n, wintypes.DWORD) for n in ("ReadIntervalTimeout", "ReadTotalTimeoutMultiplier",
                                              "ReadTotalTimeoutConstant", "WriteTotalTimeoutMultiplier",
                                              "WriteTotalTimeoutConstant")]


class Sign:
    def __init__(self, settings):
        self.s = settings
        self.lock = threading.Lock()
        self.h = None
        self.port = None
        self.kind = None
        self.sent = None            # the rows as the sign has them (bytes, 16 a row)
        self.released = False
        self.error = ""

    # -- the port
    def _choose(self):
        want = (self.s.get("plasma", "port", "auto") or "auto").upper()
        kind = (self.s.get("plasma", "kind", "auto") or "auto").lower()
        if want in ("0", "NONE", "OFF"):
            return None, None
        if want == "AUTO":
            ports = sysinfo.usb_ports(*PLASMA_ID)
            return (ports[0], "rects") if ports else (None, None)
        if kind == "auto":
            kind = "rects" if want in sysinfo.usb_ports(*PLASMA_ID) else "bitmap"
        return want, kind

    def _open(self):
        port, kind = self._choose()
        if not port:
            self.error = ""
            return False
        h = kernel32.CreateFileW("\\\\.\\" + port, 0x40000000, 0, None, 3, 0, None)    # GENERIC_WRITE, OPEN_EXISTING
        if not h or h == INVALID:
            self.error = "%s would not open" % port
            return False
        dcb = (ctypes.c_byte * 28)()                                        # a DCB
        ctypes.cast(dcb, ctypes.POINTER(wintypes.DWORD))[0] = 28            # DCBlength
        if kernel32.GetCommState(h, dcb):
            kernel32.BuildCommDCBW("%s,n,8,1" % self.s.get("plasma", "baud", "9600"), dcb)
            kernel32.SetCommState(h, dcb)
        to = COMMTIMEOUTS(0, 0, 0, 0, 250)      # a sign gone quiet never holds the pod up long
        kernel32.SetCommTimeouts(h, ctypes.byref(to))
        self.h, self.port, self.kind, self.sent, self.error = h, port, kind, None, ""
        log.info("the sign on %s (%s)", port, kind)
        if kind == "bitmap":
            self._write(b"\x1b\x47\x00")
        else:
            self._write(b"\x1b\x40")
            self.sent = bytes(16 * 32)
        return True

    def _close(self):
        if self.h:
            kernel32.CloseHandle(self.h)
        self.h, self.sent = None, None

    def _write(self, data):
        n = wintypes.DWORD(0)
        if not kernel32.WriteFile(self.h, data, len(data), ctypes.byref(n), None) or n.value != len(data):
            log.warning("the sign on %s stopped answering", self.port)
            self.error = "%s stopped answering" % self.port
            self._close()
            return False
        return True

    # -- what the pod calls
    def show(self, dots):
        """dots: a 128x32 mode-"1" image."""
        with self.lock:
            if self.released:
                return
            if not self.h and not self._open():
                return
            rows = dots.tobytes()           # mode "1": 16 bytes a row, the high bit leftmost
            out = bytearray()
            for y in range(32):
                row = rows[y * 16:(y + 1) * 16]
                if self.sent is not None and self.sent[y * 16:(y + 1) * 16] == row:
                    continue
                if self.kind == "bitmap":
                    out += b"\x1b\x50\x00" + bytes([y]) + b"\x00\x10\x01" + row
                else:
                    out += b"\x1b\x78\x00\x00" + bytes([y, 127, y])         # the row cleared
                    x = 0
                    while x < 128:
                        if row[x >> 3] >> (7 - (x & 7)) & 1:
                            x0 = x
                            while x + 1 < 128 and row[(x + 1) >> 3] >> (7 - ((x + 1) & 7)) & 1:
                                x += 1
                            out += b"\x1b\x78\x01" + bytes([x0, y, x, y])
                        x += 1
            if out and self._write(bytes(out)):
                self.sent = rows

    def release(self):
        """Let the port go for a game."""
        with self.lock:
            self.released = True
            self._close()

    def reclaim(self):
        with self.lock:
            self.released = False

    def status(self):
        port, kind = self._choose() if not self.h else (self.port, self.kind)
        return {"port": port, "kind": kind, "open": bool(self.h), "released": self.released,
                "error": self.error}
