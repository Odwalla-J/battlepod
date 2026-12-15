"""This PC's master volume (Windows Core Audio: the default output device's
IAudioEndpointVolume), by ctypes alone.

    get()          -> (volume 0-100, muted) or None if there is no output device
    set(volume)    0-100; and unmutes (unmute=False: leaves it as it is)
"""
import ctypes
from ctypes import wintypes

ole32 = ctypes.windll.ole32


class GUID(ctypes.Structure):
    _fields_ = [("a", wintypes.DWORD), ("b", wintypes.WORD), ("c", wintypes.WORD), ("d", ctypes.c_ubyte * 8)]

    def __init__(self, s):
        super().__init__()
        ole32.CLSIDFromString(s, ctypes.byref(self))


CLSID_MMDeviceEnumerator = "{BCDE0395-E52F-467C-8E3D-C4579291692E}"
IID_IMMDeviceEnumerator = "{A95664D2-9614-4F35-A746-DE8DB63617E6}"
IID_IAudioEndpointVolume = "{5CDF2C82-841E-4546-9722-0CF74078229A}"
CLSCTX_ALL = 23


def _call(obj, index, restype, *args):
    """A COM method by its place in the object's vtable."""
    vtbl = ctypes.cast(ctypes.cast(obj, ctypes.POINTER(ctypes.c_void_p))[0], ctypes.POINTER(ctypes.c_void_p))
    byref = type(ctypes.byref(ctypes.c_int()))
    argtypes = [ctypes.c_void_p] + [ctypes.c_void_p if isinstance(a, (byref, ctypes._Pointer)) else type(a) for a in args]
    fn = ctypes.WINFUNCTYPE(restype, *argtypes)(vtbl[index])
    return fn(obj, *args)


def _endpoint():
    ole32.CoInitialize(None)
    enum = ctypes.c_void_p()
    hr = ole32.CoCreateInstance(ctypes.byref(GUID(CLSID_MMDeviceEnumerator)), None, CLSCTX_ALL,
                                ctypes.byref(GUID(IID_IMMDeviceEnumerator)), ctypes.byref(enum))
    if hr or not enum:
        return None, []
    dev = ctypes.c_void_p()
    if _call(enum, 4, ctypes.HRESULT, ctypes.c_int(0), ctypes.c_int(1), ctypes.byref(dev)) or not dev:   # eRender, eMultimedia
        _call(enum, 2, ctypes.c_ulong)
        return None, []
    vol = ctypes.c_void_p()
    hr = _call(dev, 3, ctypes.HRESULT, ctypes.byref(GUID(IID_IAudioEndpointVolume)), ctypes.c_uint(CLSCTX_ALL),
               ctypes.c_void_p(None), ctypes.byref(vol))
    held = [enum, dev]
    if hr or not vol:
        for o in held:
            _call(o, 2, ctypes.c_ulong)
        return None, []
    return vol, held


def _release(vol, held):
    for o in [vol] + held:
        if o:
            _call(o, 2, ctypes.c_ulong)


def get():
    vol, held = _endpoint()
    if not vol:
        return None
    try:
        level, mute = ctypes.c_float(), wintypes.BOOL()
        _call(vol, 9, ctypes.HRESULT, ctypes.byref(level))            # GetMasterVolumeLevelScalar
        _call(vol, 15, ctypes.HRESULT, ctypes.byref(mute))            # GetMute
        return round(level.value * 100), bool(mute.value)
    finally:
        _release(vol, held)


def set(volume, unmute=True):
    vol, held = _endpoint()
    if not vol:
        return False
    try:
        v = max(0, min(100, int(volume))) / 100.0
        _call(vol, 7, ctypes.HRESULT, ctypes.c_float(v), ctypes.c_void_p(None))      # SetMasterVolumeLevelScalar
        if unmute:
            _call(vol, 14, ctypes.HRESULT, wintypes.BOOL(False), ctypes.c_void_p(None))  # SetMute(false)
        return True
    finally:
        _release(vol, held)
