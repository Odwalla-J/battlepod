"""The PC's graphics adapters, and Windows' per-program choice between them.

On a PC with two (a laptop's built-in graphics and a discrete card), Windows
names one the high-performance adapter and one the power-saving one
(IDXGIFactory6::EnumAdapterByGpuPreference). A program can be pinned to the
first under Settings > Display > Graphics; that setting is the registry value
written here (HKCU\\Software\\Microsoft\\DirectX\\UserGpuPreferences).

Windows honours it for Direct3D 9 and later. MW4 draws through DirectDraw /
Direct3D 7, which renders on the adapter that drives the display whatever the
setting says: on a laptop whose screen hangs off the built-in graphics the
game stays there. It is set anyway, so whatever in the game's process does
use Direct3D 9+ (and the game itself, behind a renderer that translates
DirectDraw) gets the discrete card.
"""
import ctypes
import winreg
from ctypes import wintypes

PREFS = r"Software\Microsoft\DirectX\UserGpuPreferences"
VENDORS = {0x10DE: "NVIDIA", 0x1002: "AMD", 0x8086: "Intel", 0x1414: "Microsoft"}


class _GUID(ctypes.Structure):
    _fields_ = [("a", ctypes.c_uint32), ("b", ctypes.c_uint16), ("c", ctypes.c_uint16), ("d", ctypes.c_ubyte * 8)]


class _LUID(ctypes.Structure):
    _fields_ = [("low", wintypes.DWORD), ("high", wintypes.LONG)]


class _DESC1(ctypes.Structure):
    _fields_ = [("Description", ctypes.c_wchar * 128), ("VendorId", ctypes.c_uint), ("DeviceId", ctypes.c_uint),
                ("SubSysId", ctypes.c_uint), ("Revision", ctypes.c_uint), ("DedicatedVideoMemory", ctypes.c_size_t),
                ("DedicatedSystemMemory", ctypes.c_size_t), ("SharedSystemMemory", ctypes.c_size_t),
                ("AdapterLuid", _LUID), ("Flags", ctypes.c_uint)]


def _guid(a, b, c, *d):
    return _GUID(a, b, c, (ctypes.c_ubyte * 8)(*d))


IID_FACTORY1 = _guid(0x770AAE78, 0xF26F, 0x4DBA, 0xA8, 0x29, 0x25, 0x3C, 0x83, 0xD1, 0xB3, 0x87)
IID_FACTORY6 = _guid(0xC1B6694F, 0xFF09, 0x44A9, 0xB0, 0x3C, 0x77, 0x90, 0x0A, 0x0A, 0x1D, 0x17)
IID_ADAPTER1 = _guid(0x29038F61, 0x3839, 0x4626, 0x91, 0xFD, 0x08, 0x68, 0x79, 0x01, 0x1A, 0x05)
HIGH_PERFORMANCE, MINIMUM_POWER = 2, 1


def _vt(obj, i, restype, *args):
    table = ctypes.cast(ctypes.cast(obj, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    return ctypes.WINFUNCTYPE(restype, ctypes.c_void_p, *args)(table[i])


def _desc(adapter):
    d = _DESC1()
    _vt(adapter, 10, ctypes.c_long, ctypes.POINTER(_DESC1))(adapter, ctypes.byref(d))   # GetDesc1
    _vt(adapter, 2, ctypes.c_ulong)(adapter)                                              # Release
    return {"name": d.Description.strip(), "vendor": VENDORS.get(d.VendorId, "%04X" % d.VendorId),
            "luid": "%08x_%08x" % (d.AdapterLuid.high & 0xFFFFFFFF, d.AdapterLuid.low),
            "vram_mb": d.DedicatedVideoMemory // 2 ** 20, "software": bool(d.Flags & 2)}


def adapters():
    """Hardware adapters, and which Windows ranks first for performance and
    for power: {"all": [...], "fast": desc, "frugal": desc}; empty if DXGI
    cannot say (an old Windows, no driver)."""
    try:
        dxgi = ctypes.WinDLL("dxgi")
        f = ctypes.c_void_p()
        if dxgi.CreateDXGIFactory1(ctypes.byref(IID_FACTORY1), ctypes.byref(f)):
            return {}
    except OSError:
        return {}
    out = {"all": []}
    i = 0
    while True:
        a = ctypes.c_void_p()
        if _vt(f, 12, ctypes.c_long, ctypes.c_uint, ctypes.POINTER(ctypes.c_void_p))(f, i, ctypes.byref(a)):
            break                                                                         # EnumAdapters1 ran out
        d = _desc(a)
        if not d["software"]:
            out["all"].append(d)
        i += 1
    f6 = ctypes.c_void_p()
    if not _vt(f, 0, ctypes.c_long, ctypes.POINTER(_GUID), ctypes.POINTER(ctypes.c_void_p))(
            f, ctypes.byref(IID_FACTORY6), ctypes.byref(f6)):                                # QueryInterface
        enum = _vt(f6, 29, ctypes.c_long, ctypes.c_uint, ctypes.c_int, ctypes.POINTER(_GUID),
                   ctypes.POINTER(ctypes.c_void_p))                                       # EnumAdapterByGpuPreference
        for key, pref in (("fast", HIGH_PERFORMANCE), ("frugal", MINIMUM_POWER)):
            a = ctypes.c_void_p()
            if not enum(f6, 0, pref, ctypes.byref(IID_ADAPTER1), ctypes.byref(a)):
                out[key] = _desc(a)
        _vt(f6, 2, ctypes.c_ulong)(f6)
    _vt(f, 2, ctypes.c_ulong)(f)
    return out


def discrete():
    """The discrete adapter when Windows has a faster one than its
    power-saving one, else None."""
    a = adapters()
    fast, frugal = a.get("fast"), a.get("frugal")
    if fast and frugal and fast["luid"] != frugal["luid"] and not fast["software"]:
        return fast
    return None


def preference(exe):
    """Windows' GPU choice for exe: 0 let Windows decide, 1 power saving, 2 high performance."""
    try:
        with winreg.OpenKey(winreg.HKEY_CURRENT_USER, PREFS) as k:
            v = winreg.QueryValueEx(k, exe)[0]
    except OSError:
        return 0
    for part in str(v).split(";"):
        if part.startswith("GpuPreference="):
            try:
                return int(part.split("=", 1)[1])
            except ValueError:
                return 0
    return 0


def prefer_fast(exes):
    """Each of exes on the high-performance adapter, kept as Windows keeps it
    (other settings in the value left as they are); those it changed."""
    changed = []
    with winreg.CreateKey(winreg.HKEY_CURRENT_USER, PREFS) as k:
        for exe in exes:
            if preference(exe) == HIGH_PERFORMANCE:
                continue
            try:
                old = str(winreg.QueryValueEx(k, exe)[0])
            except OSError:
                old = ""
            parts = [p for p in old.split(";") if p and not p.startswith("GpuPreference=")]
            winreg.SetValueEx(k, exe, 0, winreg.REG_SZ, ";".join(["GpuPreference=2"] + parts) + ";")
            changed.append(exe)
    return changed


if __name__ == "__main__":
    import json
    print(json.dumps({"adapters": adapters(), "discrete": discrete()}, indent=1))
