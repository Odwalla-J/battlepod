"""The pod's windows: one per screen, each showing a picture drawn by
render.py. On a pod they cover their monitors (topmost, no frame, no
cursor); in development ([dev] windowed = 1) each is an ordinary window, so
a pod's screens can be seen side by side on one monitor.

All windows live on one thread with its own message loop; set() and hide()
may be called from any thread."""
import ctypes
import threading
from ctypes import wintypes

user32 = ctypes.windll.user32
gdi32 = ctypes.windll.gdi32
kernel32 = ctypes.windll.kernel32

WNDPROC = ctypes.WINFUNCTYPE(ctypes.c_ssize_t, wintypes.HWND, ctypes.c_uint, wintypes.WPARAM, wintypes.LPARAM)
user32.DefWindowProcW.restype = ctypes.c_ssize_t
user32.DefWindowProcW.argtypes = [wintypes.HWND, ctypes.c_uint, wintypes.WPARAM, wintypes.LPARAM]
user32.CreateWindowExW.restype = wintypes.HWND
user32.CreateWindowExW.argtypes = [wintypes.DWORD, wintypes.LPCWSTR, wintypes.LPCWSTR, wintypes.DWORD,
                                   ctypes.c_int, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                   wintypes.HWND, wintypes.HMENU, wintypes.HINSTANCE, wintypes.LPVOID]
user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND, ctypes.c_int, ctypes.c_int, ctypes.c_int,
                                ctypes.c_int, ctypes.c_uint]
user32.BeginPaint.restype = wintypes.HDC
user32.BeginPaint.argtypes = [wintypes.HWND, ctypes.c_void_p]
user32.EndPaint.argtypes = [wintypes.HWND, ctypes.c_void_p]
user32.GetClientRect.argtypes = [wintypes.HWND, ctypes.c_void_p]
user32.InvalidateRect.argtypes = [wintypes.HWND, ctypes.c_void_p, wintypes.BOOL]
user32.ShowWindow.argtypes = [wintypes.HWND, ctypes.c_int]
user32.PostMessageW.argtypes = [wintypes.HWND, ctypes.c_uint, wintypes.WPARAM, wintypes.LPARAM]
user32.SetCursor.argtypes = [wintypes.HANDLE]
user32.AdjustWindowRectEx.argtypes = [ctypes.c_void_p, wintypes.DWORD, wintypes.BOOL, wintypes.DWORD]
user32.SetWindowTextW.argtypes = [wintypes.HWND, wintypes.LPCWSTR]
user32.LoadCursorW.restype = wintypes.HANDLE
user32.LoadCursorW.argtypes = [wintypes.HINSTANCE, ctypes.c_void_p]
gdi32.StretchDIBits.argtypes = [wintypes.HDC] + [ctypes.c_int] * 8 + [ctypes.c_void_p, ctypes.c_void_p,
                                                                       wintypes.UINT, wintypes.DWORD]
gdi32.SetStretchBltMode.argtypes = [wintypes.HDC, ctypes.c_int]
kernel32.GetModuleHandleW.restype = wintypes.HMODULE


class WNDCLASSW(ctypes.Structure):
    _fields_ = [("style", ctypes.c_uint), ("lpfnWndProc", WNDPROC), ("cbClsExtra", ctypes.c_int),
                ("cbWndExtra", ctypes.c_int), ("hInstance", wintypes.HINSTANCE), ("hIcon", wintypes.HICON),
                ("hCursor", wintypes.HANDLE), ("hbrBackground", wintypes.HBRUSH),
                ("lpszMenuName", wintypes.LPCWSTR), ("lpszClassName", wintypes.LPCWSTR)]


class PAINTSTRUCT(ctypes.Structure):
    _fields_ = [("hdc", wintypes.HDC), ("fErase", wintypes.BOOL), ("rcPaint", wintypes.RECT),
                ("fRestore", wintypes.BOOL), ("fIncUpdate", wintypes.BOOL), ("rgbReserved", ctypes.c_byte * 32)]


class BITMAPINFOHEADER(ctypes.Structure):
    _fields_ = [("biSize", wintypes.DWORD), ("biWidth", ctypes.c_long), ("biHeight", ctypes.c_long),
                ("biPlanes", wintypes.WORD), ("biBitCount", wintypes.WORD), ("biCompression", wintypes.DWORD),
                ("biSizeImage", wintypes.DWORD), ("biXPelsPerMeter", ctypes.c_long),
                ("biYPelsPerMeter", ctypes.c_long), ("biClrUsed", wintypes.DWORD),
                ("biClrImportant", wintypes.DWORD)]


WM_PAINT, WM_ERASEBKGND, WM_SETCURSOR, WM_CLOSE, WM_APP = 0x000F, 0x0014, 0x0020, 0x0010, 0x8000
WS_POPUP, WS_OVERLAPPEDWINDOW, WS_VISIBLE = 0x80000000, 0x00CF0000, 0x10000000
WS_EX_TOPMOST, WS_EX_TOOLWINDOW = 0x00000008, 0x00000080
HWND_TOPMOST = wintypes.HWND(-1)
SWP_NOMOVE, SWP_NOSIZE, SWP_NOACTIVATE, SWP_SHOWWINDOW = 0x0002, 0x0001, 0x0010, 0x0040


class Screens:
    """screens: [{"key", "title", "x", "y", "w", "h"}] - where each window
    goes and its client size."""

    def __init__(self, screens, windowed=False, on_close=None):
        self.screens = screens
        self.windowed = windowed
        self.on_close = on_close
        self.pics = {}                  # key -> (bgrx bytes, w, h)
        self.hwnd = {}                  # key -> window
        self.key_of = {}
        self.shown = False
        self.lock = threading.Lock()
        self._proc = WNDPROC(self._wndproc)
        self._ready = threading.Event()
        threading.Thread(target=self._run, name="screens", daemon=True).start()
        self._ready.wait(5)

    # -- any thread
    def set(self, key, image):
        """A Pillow image for a screen (any size: it is stretched to fit)."""
        im = image.convert("RGB")
        data = im.tobytes("raw", "BGRX")
        with self.lock:
            self.pics[key] = (data, im.width, im.height)
        h = self.hwnd.get(key)
        if h:
            user32.InvalidateRect(h, None, False)

    def show(self):
        if not self.shown:
            self.shown = True
            self._post(WM_APP, 1)

    def hide(self):
        """Out of the way of a game: the windows go, their pictures stay."""
        if self.shown:
            self.shown = False
            self._post(WM_APP, 0)

    def _post(self, msg, wp=0):
        if self.hwnd:
            user32.PostMessageW(next(iter(self.hwnd.values())), msg, wp, 0)

    # -- the windows' thread
    def _wndproc(self, h, msg, wp, lp):
        if msg == WM_ERASEBKGND:
            return 1
        if msg == WM_SETCURSOR and not self.windowed:
            user32.SetCursor(None)          # a pod has no mouse
            return 1
        if msg == WM_CLOSE:
            if self.windowed and self.on_close:
                self.on_close()
            return 0
        if msg == WM_PAINT:
            ps = PAINTSTRUCT()
            dc = user32.BeginPaint(h, ctypes.byref(ps))
            rc = wintypes.RECT()
            user32.GetClientRect(h, ctypes.byref(rc))
            with self.lock:
                pic = self.pics.get(self.key_of.get(h))
            if pic:
                data, w, ht = pic
                bi = BITMAPINFOHEADER(ctypes.sizeof(BITMAPINFOHEADER), w, -ht, 1, 32, 0, 0, 0, 0, 0, 0)
                gdi32.SetStretchBltMode(dc, 4)      # HALFTONE: smooth when scaled down
                gdi32.StretchDIBits(dc, 0, 0, rc.right, rc.bottom, 0, 0, w, ht, data, ctypes.byref(bi), 0,
                                    0x00CC0020)
            user32.EndPaint(h, ctypes.byref(ps))
            return 0
        if msg == WM_APP:
            for hw in self.hwnd.values():
                if wp:
                    if self.windowed:
                        user32.ShowWindow(hw, 4)    # SW_SHOWNOACTIVATE
                    else:
                        user32.SetWindowPos(hw, HWND_TOPMOST, 0, 0, 0, 0,
                                            SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW)
                    user32.InvalidateRect(hw, None, False)
                else:
                    user32.ShowWindow(hw, 0)
            return 0
        return user32.DefWindowProcW(h, msg, wp, lp)

    def _run(self):
        try:
            user32.SetProcessDPIAware()
        except AttributeError:
            pass
        inst = kernel32.GetModuleHandleW(None)
        wc = WNDCLASSW(0, self._proc, 0, 0, inst, None, user32.LoadCursorW(None, ctypes.c_void_p(32512)),
                       None, None, "TeslaTechScreen")
        user32.RegisterClassW(ctypes.byref(wc))
        for s in self.screens:
            if self.windowed:
                style, ex = WS_OVERLAPPEDWINDOW, 0
                rc = wintypes.RECT(0, 0, s["w"], s["h"])
                user32.AdjustWindowRectEx(ctypes.byref(rc), style, False, ex)
                x, y, w, h = s["x"], s["y"], rc.right - rc.left, rc.bottom - rc.top
            else:
                style, ex = WS_POPUP, WS_EX_TOPMOST | WS_EX_TOOLWINDOW
                x, y, w, h = s["x"], s["y"], s["w"], s["h"]
            hw = user32.CreateWindowExW(ex, "TeslaTechScreen", s.get("title", "TeslaTech"), style, x, y, w, h,
                                        None, None, inst, None)
            self.hwnd[s["key"]] = hw
            self.key_of[hw] = s["key"]
        self._ready.set()
        msg = wintypes.MSG()
        while user32.GetMessageW(ctypes.byref(msg), None, 0, 0) > 0:
            user32.TranslateMessage(ctypes.byref(msg))
            user32.DispatchMessageW(ctypes.byref(msg))
