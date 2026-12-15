"""What a TeslaTech machine has: monitors, controllers, serial ports, running
programs, disk. Windows only, ctypes only (the bundled Python has nothing
else)."""
import ctypes
import os
import shutil
import time
import winreg
from ctypes import wintypes

user32 = ctypes.windll.user32
kernel32 = ctypes.windll.kernel32


def dpi_aware():
    try:
        user32.SetProcessDPIAware()
    except AttributeError:
        pass


def monitors():
    """Every monitor: 1 the primary, then the rest in Windows' order."""

    class MONITORINFOEX(ctypes.Structure):
        _fields_ = [("cbSize", wintypes.DWORD), ("rcMonitor", wintypes.RECT), ("rcWork", wintypes.RECT),
                    ("dwFlags", wintypes.DWORD), ("szDevice", ctypes.c_wchar * 32)]

    found = []
    PROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HMONITOR, wintypes.HDC,
                              ctypes.POINTER(wintypes.RECT), wintypes.LPARAM)

    def cb(hm, dc, r, lp):
        mi = MONITORINFOEX()
        mi.cbSize = ctypes.sizeof(mi)
        user32.GetMonitorInfoW(wintypes.HMONITOR(hm), ctypes.byref(mi))
        m = mi.rcMonitor
        found.append({"primary": bool(mi.dwFlags & 1), "device": mi.szDevice,
                      "x": m.left, "y": m.top, "w": m.right - m.left, "h": m.bottom - m.top})
        return True

    dpi_aware()
    user32.EnumDisplayMonitors(None, None, PROC(cb), 0)
    found.sort(key=lambda m: not m["primary"])
    for i, m in enumerate(found):
        m["n"] = i + 1
    return found


class JOYCAPSA(ctypes.Structure):
    _fields_ = [("wMid", wintypes.WORD), ("wPid", wintypes.WORD), ("szPname", ctypes.c_char * 32)] + \
               [(n, wintypes.UINT) for n in ("wXmin", "wXmax", "wYmin", "wYmax", "wZmin", "wZmax", "wNumButtons",
                                             "wPeriodMin", "wPeriodMax", "wRmin", "wRmax", "wUmin", "wUmax",
                                             "wVmin", "wVmax", "wCaps", "wMaxAxes", "wNumAxes", "wMaxButtons")] + \
               [("szRegKey", ctypes.c_char * 32), ("szOEMVxD", ctypes.c_char * 260)]


class JOYINFOEX(ctypes.Structure):
    _fields_ = [(n, wintypes.DWORD) for n in ("dwSize", "dwFlags", "dwXpos", "dwYpos", "dwZpos", "dwRpos",
                                              "dwUpos", "dwVpos", "dwButtons", "dwButtonNumber", "dwPOV",
                                              "dwReserved1", "dwReserved2")]


def _joy_name(vid, pid, n):
    key = r"System\CurrentControlSet\Control\MediaProperties\PrivateProperties\Joystick\OEM\VID_%04X&PID_%04X" % (vid, pid)
    for root in (winreg.HKEY_CURRENT_USER, winreg.HKEY_LOCAL_MACHINE):
        try:
            with winreg.OpenKey(root, key) as k:
                return winreg.QueryValueEx(k, "OEMName")[0]
        except OSError:
            pass
    return "controller %d" % n


def joysticks():
    """USB controllers (winmm, as the shims read them): each axis 0..1000,
    the buttons held (from 1), the hat in hundredths of a degree or None."""
    try:
        w = ctypes.windll.winmm
    except OSError:
        return []
    out = []
    for i in range(min(w.joyGetNumDevs(), 16)):
        c, st = JOYCAPSA(), JOYINFOEX()
        st.dwSize, st.dwFlags = ctypes.sizeof(st), 0xFF
        if w.joyGetDevCapsA(i, ctypes.byref(c), ctypes.sizeof(c)) or w.joyGetPosEx(i, ctypes.byref(st)):
            continue
        axes = {}
        for n, lo, hi, v in (("X", c.wXmin, c.wXmax, st.dwXpos), ("Y", c.wYmin, c.wYmax, st.dwYpos),
                             ("Z", c.wZmin, c.wZmax, st.dwZpos), ("R", c.wRmin, c.wRmax, st.dwRpos),
                             ("U", c.wUmin, c.wUmax, st.dwUpos), ("V", c.wVmin, c.wVmax, st.dwVpos)):
            if len(axes) < c.wNumAxes and hi > lo:
                axes[n] = max(0, min(1000, (v - lo) * 1000 // (hi - lo)))
        out.append({"n": i, "ids": "%04X:%04X" % (c.wMid, c.wPid), "name": _joy_name(c.wMid, c.wPid, i),
                    "axes": axes, "buttons": [b + 1 for b in range(min(c.wNumButtons, 32)) if st.dwButtons >> b & 1],
                    "nbuttons": c.wNumButtons,
                    "hat": st.dwPOV if (c.wCaps & 0x10) and st.dwPOV < 36000 else None})
    return out


def com_ports():
    """The serial ports present now: {"COM3": "\\Device\\..."}."""
    out = {}
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, r"HARDWARE\DEVICEMAP\SERIALCOMM") as k:
            i = 0
            while True:
                try:
                    dev, port, _ = winreg.EnumValue(k, i)
                except OSError:
                    break
                out[str(port).upper()] = dev
                i += 1
    except OSError:
        pass
    return out


def usb_ports(vid, pid):
    """The COM ports Windows gave a USB device (by its ids) that are present
    now - a board unplugged leaves its port's name behind, so it is checked
    against the ports present."""
    present = com_ports()
    found = []
    base = r"SYSTEM\CurrentControlSet\Enum\USB"
    try:
        with winreg.OpenKey(winreg.HKEY_LOCAL_MACHINE, base) as usb:
            i = 0
            while True:
                try:
                    name = winreg.EnumKey(usb, i)
                except OSError:
                    break
                i += 1
                if not name.upper().startswith("VID_%04X&PID_%04X" % (vid, pid)):
                    continue
                with winreg.OpenKey(usb, name) as dk:
                    j = 0
                    while True:
                        try:
                            inst = winreg.EnumKey(dk, j)
                        except OSError:
                            break
                        j += 1
                        try:
                            with winreg.OpenKey(dk, inst + r"\Device Parameters") as pk:
                                port = str(winreg.QueryValueEx(pk, "PortName")[0]).upper()
                        except OSError:
                            continue
                        if port in present:
                            found.append(port)
    except OSError:
        pass
    return sorted(set(found))


class PROCESSENTRY32W(ctypes.Structure):
    _fields_ = [("dwSize", wintypes.DWORD), ("cntUsage", wintypes.DWORD), ("th32ProcessID", wintypes.DWORD),
                ("th32DefaultHeapID", ctypes.c_size_t), ("th32ModuleID", wintypes.DWORD),
                ("cntThreads", wintypes.DWORD), ("th32ParentProcessID", wintypes.DWORD),
                ("pcPriClassBase", ctypes.c_long), ("dwFlags", wintypes.DWORD), ("szExeFile", ctypes.c_wchar * 260)]


kernel32.CreateToolhelp32Snapshot.restype = wintypes.HANDLE
kernel32.Process32FirstW.argtypes = kernel32.Process32NextW.argtypes = [wintypes.HANDLE, ctypes.c_void_p]
kernel32.CloseHandle.argtypes = [wintypes.HANDLE]


def exe_names():
    """Every running program's file name, lower case."""
    snap = kernel32.CreateToolhelp32Snapshot(0x2, 0)
    out = []
    if not snap or snap == wintypes.HANDLE(-1).value:
        return out
    e = PROCESSENTRY32W()
    e.dwSize = ctypes.sizeof(e)
    ok = kernel32.Process32FirstW(snap, ctypes.byref(e))
    while ok:
        out.append(e.szExeFile.lower())
        ok = kernel32.Process32NextW(snap, ctypes.byref(e))
    kernel32.CloseHandle(snap)
    return out


def disk_free_gb(path):
    try:
        return round(shutil.disk_usage(path).free / 2 ** 30, 1)
    except OSError:
        return None


kernel32.GetTickCount64.restype = ctypes.c_ulonglong


def uptime_s():
    return int(kernel32.GetTickCount64() // 1000)


def computer_name():
    return os.environ.get("COMPUTERNAME", "")


_started = time.time()


def app_uptime_s():
    return int(time.time() - _started)
