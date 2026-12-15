"""A player's receipt, for a thermal receipt printer: drawn as a picture
(Pillow), sent to the printer as ESC/POS raster - what thermal printers
take - raw, through the Windows printer it is installed as (any driver that
passes RAW data, which receipt printers' drivers and "Generic / Text Only"
do).

    [printer] name = the Windows printer (empty: none chosen yet)
              width = 576 (dots across: 80 mm paper at 203 dpi; 384 for 58 mm)
              cut = 1 (cut the paper after each receipt)
"""
import ctypes
import os
import time
from ctypes import wintypes

from PIL import Image, ImageDraw, ImageFont

FONTS = os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "Fonts")
winspool = ctypes.WinDLL("winspool.drv")


# ------------------------------------------------------------ the printers
class PRINTER_INFO_4(ctypes.Structure):
    _fields_ = [("pPrinterName", wintypes.LPWSTR), ("pServerName", wintypes.LPWSTR), ("Attributes", wintypes.DWORD)]


class DOC_INFO_1(ctypes.Structure):
    _fields_ = [("pDocName", wintypes.LPWSTR), ("pOutputFile", wintypes.LPWSTR), ("pDatatype", wintypes.LPWSTR)]


def printers():
    """The Windows printers' names."""
    flags = 0x2 | 0x4               # PRINTER_ENUM_LOCAL | PRINTER_ENUM_CONNECTIONS
    need, count = wintypes.DWORD(), wintypes.DWORD()
    winspool.EnumPrintersW(flags, None, 4, None, 0, ctypes.byref(need), ctypes.byref(count))
    if not need.value:
        return []
    buf = (ctypes.c_byte * need.value)()
    if not winspool.EnumPrintersW(flags, None, 4, buf, need, ctypes.byref(need), ctypes.byref(count)):
        return []
    arr = ctypes.cast(buf, ctypes.POINTER(PRINTER_INFO_4))
    return sorted(arr[i].pPrinterName for i in range(count.value))


def send_raw(printer, data, title="Receipt"):
    """Bytes to a Windows printer as they are (RAW)."""
    h = wintypes.HANDLE()
    if not winspool.OpenPrinterW(printer, ctypes.byref(h), None):
        raise OSError("the printer %s cannot be opened" % printer)
    try:
        doc = DOC_INFO_1(title, None, "RAW")
        if not winspool.StartDocPrinterW(h, 1, ctypes.byref(doc)):
            raise OSError("the printer %s would not start a document" % printer)
        try:
            winspool.StartPagePrinter(h)
            n = wintypes.DWORD()
            buf = ctypes.create_string_buffer(data, len(data))
            if not winspool.WritePrinter(h, buf, len(data), ctypes.byref(n)) or n.value != len(data):
                raise OSError("the printer %s took only part of the receipt" % printer)
            winspool.EndPagePrinter(h)
        finally:
            winspool.EndDocPrinter(h)
    finally:
        winspool.ClosePrinter(h)


def escpos(img, cut=True):
    """A 1-bit picture as ESC/POS: initialise, raster (GS v 0) in bands of up
    to 255 rows, feed, cut."""
    # a clean threshold, not dithering: text with speckled edges prints badly on a thermal head
    img = img.convert("L").point(lambda v: 255 if v > 150 else 0).convert("1", dither=Image.Dither.NONE)
    w, h = img.size
    wb = (w + 7) // 8
    out = bytearray(b"\x1b\x40")                    # ESC @
    raw = img.tobytes()                             # 1 = white in Pillow's "1": printers want 1 = black
    for top in range(0, h, 255):
        rows = min(255, h - top)
        out += b"\x1d\x76\x30\x00" + bytes([wb & 255, wb >> 8, rows & 255, rows >> 8])
        band = raw[top * wb:(top + rows) * wb]
        out += bytes(b ^ 0xFF for b in band)
    out += b"\x1b\x64\x04"                          # feed 4 lines
    if cut:
        out += b"\x1d\x56\x42\x00"                  # partial cut
    return bytes(out)


# ------------------------------------------------------------ the picture
def font(size, weight="Bold"):
    try:
        f = ImageFont.truetype(os.path.join(FONTS, "bahnschrift.ttf"), size)
        try:
            f.set_variation_by_name(weight)
        except (OSError, ValueError, AttributeError):
            pass
        return f
    except OSError:
        return ImageFont.truetype(os.path.join(FONTS, "segoeuib.ttf" if weight != "Regular" else "segoeui.ttf"), size)


def ordinal(n):
    try:
        n = int(n)
    except (TypeError, ValueError):
        return str(n)
    return "%d%s" % (n, "th" if 10 <= n % 100 <= 20 else {1: "st", 2: "nd", 3: "rd"}.get(n % 10, "th"))


def receipt(game, row, results, columns, track="", width=576):
    """One player's receipt: the game, when and where, their place, score and
    the game's own numbers, then the whole field. Black on white."""
    H = 2400
    im = Image.new("L", (width, H), 255)
    d = ImageDraw.Draw(im)
    m = 24                          # margin
    y = 20

    def line(y, thick=3):
        d.rectangle((m, y, width - m, y + thick), fill=0)
        return y + thick

    def text(y, s, f, anchor="mt", x=None):
        d.text((width // 2 if x is None else x, y), s, font=f, fill=0, anchor=anchor)
        return y + f.size + 6

    size = 52
    while size > 24 and font(size).getlength(game.upper()) > width - 2 * m:
        size -= 2
    y = text(y, game.upper(), font(size))
    if track:
        y = text(y, track, font(28, "SemiBold"))
    y = text(y, time.strftime("%d %b %Y  %H:%M"), font(24, "Regular"))
    y = line(y + 8) + 26
    y = text(y, row.get("pilot") or "Pilot", font(64))
    if row.get("vehicle"):
        y = text(y, row["vehicle"], font(30, "SemiBold"))
    y += 18
    d.rounded_rectangle((m + 40, y, width - m - 40, y + 150), radius=18, fill=0)
    d.text((width // 2, y + 20), "PLACE", font=font(24, "SemiBold"), fill=255, anchor="mt")
    d.text((width // 2, y + 52), "%s of %d" % (ordinal(row.get("place")), len(results)), font=font(76), fill=255,
           anchor="mt")
    y += 180
    stats = [(label, row.get(key)) for key, label in (columns or {"score": "Score"}).items() if row.get(key) is not None]
    if stats:
        cw = (width - 2 * m) // len(stats)
        for i, (label, v) in enumerate(stats):
            cx = m + cw * i + cw // 2
            d.text((cx, y), str(v), font=font(54), fill=0, anchor="mt")
            d.text((cx, y + 62), label.upper(), font=font(20, "SemiBold"), fill=0, anchor="mt")
        y += 104
    y = line(y + 6, 2) + 16
    y = text(y, "THE FIELD", font(22, "SemiBold"))
    key = next(iter(columns or {"score": 1}))
    for r in results:
        bold = r is row or (r.get("pilot") == row.get("pilot") and r.get("pod") == row.get("pod"))
        f = font(28 if bold else 26, "Bold" if bold else "Regular")
        d.text((m, y), "%s  %s" % (ordinal(r.get("place")), r.get("pilot") or ""), font=f, fill=0)
        d.text((width - m, y), str(r.get(key, "")), font=f, fill=0, anchor="ra")
        y += f.size + 10
    y = line(y + 10, 2) + 20
    y = text(y, "Thanks for playing", font(28, "SemiBold"))
    return im.crop((0, 0, width, y + 30))
