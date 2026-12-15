"""The pod's splash screens, drawn with Pillow: one picture per screen for
the pod's state. Placeholder art until the splash screens are designed - a
game's own logo is used when assets/games/<id>/logo.png exists.

A view (`v`) is what the pod shows: {"state", "game", "seat", "result",
"num", "service", "identify", "test", "role", "label"}. Screens:

    main    the pod's view screen: everything
    mfd     the MFD card, 1280x480: two 640x480 heads, each head's red,
            green and blue channels a monochrome MFD, as the Tesla pods'
            card drove them ([mfd] tiles, the shims' order L:R,L:G,L:B,R:R,R:G)
    radar   640x480, turned for a monitor stood on its side ([radar] rotate)
    aux     any other monitor: black, the game's colour faintly
    plasma  the 128x32 dot sign, one bit a dot
"""
import os

from PIL import Image, ImageDraw, ImageFilter, ImageFont

from ..common import conf
from ..common.games import game
from .font5x7 import FONT5X7

FONTS = os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "Fonts")
_font_cache = {}


def font(size, weight="Bold"):
    """Bahnschrift (condensed, Windows 10's own) in a weight; Segoe UI if not."""
    key = (size, weight)
    f = _font_cache.get(key)
    if f is None:
        try:
            f = ImageFont.truetype(os.path.join(FONTS, "bahnschrift.ttf"), size)
            try:
                f.set_variation_by_name(weight)
            except (OSError, ValueError, AttributeError):
                pass
        except OSError:
            f = ImageFont.truetype(os.path.join(FONTS, "segoeuib.ttf" if weight != "Regular" else "segoeui.ttf"),
                                   size)
        _font_cache[key] = f
    return f


def colour(v):
    g = game(v.get("game") or "")
    return g["colour"] if g else (120, 140, 160)


def spaced(text, n=1):
    """LETTER SPACED, for small capitals."""
    return (" " * n).join(text.upper())


def ordinal(n):
    try:
        n = int(n)
    except (TypeError, ValueError):
        return str(n or "")
    return "%d%s" % (n, "th" if 10 <= n % 100 <= 20 else {1: "st", 2: "nd", 3: "rd"}.get(n % 10, "th"))


def text_c(d, xy, text, f, fill, anchor="mm"):
    d.text(xy, text, font=f, fill=fill, anchor=anchor)


def fit(text, w, size, weight="Bold"):
    """The largest font no bigger than `size` that fits `text` in `w`."""
    while size > 10:
        f = font(size, weight)
        if f.getlength(text) <= w:
            return f
        size = int(size * 0.9)
    return font(10, weight)


def backdrop(w, h, rgb, strength=0.22):
    """Black, with a soft glow of the game's colour from below."""
    small = Image.new("RGB", (64, 36), (0, 0, 0))
    d = ImageDraw.Draw(small)
    r, g, b = rgb
    for i in range(18, 0, -1):
        k = strength * (1 - i / 18) ** 1.6
        d.ellipse((32 - i * 3, 34 - i * 1.6, 32 + i * 3, 34 + i * 1.6), fill=(int(r * k), int(g * k), int(b * k)))
    return small.filter(ImageFilter.GaussianBlur(3)).resize((w, h), Image.BILINEAR)


def logo(gid, max_w, max_h):
    """The game's logo: its PNG if there is one, else its name set large."""
    g = game(gid)
    if not g:
        return None
    p = os.path.join(conf.ASSETS, "games", gid, "logo.png")
    if os.path.exists(p):
        im = Image.open(p).convert("RGBA")
        im.thumbnail((max_w, max_h), Image.LANCZOS)
        return im
    words = g["short"]
    f = fit(words, max_w, int(max_h * 0.62))
    tw = int(f.getlength(words)) + 8
    th = int(max_h)
    im = Image.new("RGBA", (tw, th), (0, 0, 0, 0))
    d = ImageDraw.Draw(im)
    d.text((tw // 2, th // 2), words, font=f, fill=(255, 255, 255, 255), anchor="mm")
    bar = max(3, th // 28)
    d.rectangle((tw * 0.18, th - bar * 2, tw * 0.82, th - bar), fill=g["colour"] + (255,))
    return im


def seat_line(seat):
    """The pilot's ride, as words: 'Mad Cat - Blue, Celtic'."""
    if not seat:
        return ""
    ride = seat.get("vehicle") or seat.get("mech") or ""
    extra = [x for x in (seat.get("colour") or seat.get("color"), seat.get("badge") or seat.get("camo")) if x]
    return ride + (("  \u00b7  " + ", ".join(extra)) if extra and ride else ", ".join(extra))


# ------------------------------------------------------------ main screen
def main_screen(v, w, h):
    st = v.get("state")
    rgb = colour(v)
    num = v.get("num") or 0
    if v.get("test"):
        return test_pattern(w, h, "Pod %s - main screen" % (num or "?"), v["test"])
    if v.get("identify"):
        return identify(w, h, num, v.get("label") or "MAIN SCREEN")
    im = backdrop(w, h, rgb, 0.0 if st == "idle" or not v.get("game") else 0.26)
    d = ImageDraw.Draw(im)
    u = h / 1080.0                                      # everything scales with the screen
    grey = (70, 74, 80)

    # The pod's number, small, always.
    text_c(d, (int(48 * u), int(40 * u)), "POD %s" % (num or "-"), font(int(30 * u), "SemiBold"), grey, "lt")

    if not num:
        text_c(d, (w // 2, int(h * 0.45)), "POD NUMBER NOT SET", font(int(84 * u)), (230, 230, 230))
        text_c(d, (w // 2, int(h * 0.56)), "Set it from the console: Pods > this pod > Pod number",
               font(int(34 * u), "Regular"), (130, 130, 130))
        return im
    if not v.get("service", True):
        text_c(d, (w // 2, h // 2), "OUT OF SERVICE", font(int(96 * u)), (110, 110, 110))
        return im
    if st == "idle" or not v.get("game"):
        return im

    seat = v.get("seat") or {}
    if st == "selected" or (st in ("setup", "launching") and not seat):
        lg = logo(v["game"], int(w * 0.62), int(h * 0.34))
        if lg:
            im.paste(lg, ((w - lg.width) // 2, int(h * 0.40) - lg.height // 2), lg)
        text_c(d, (w // 2, int(h * 0.70)), spaced("Awaiting match setup"), font(int(30 * u), "SemiBold"),
               (150, 150, 150))
        return im

    # A pilot is in this pod: the game's logo small, the pilot large.
    lg = logo(v["game"], int(w * 0.30), int(h * 0.15))
    if lg:
        im.paste(lg, ((w - lg.width) // 2, int(h * 0.16) - lg.height // 2), lg)
    name = (seat.get("pilot") or "Pilot").upper()
    if st == "ended":
        res = v.get("result") or {}
        text_c(d, (w // 2, int(h * 0.33)), spaced("Match over"), font(int(36 * u), "SemiBold"), (170, 170, 170))
        place = ordinal(res.get("place"))
        text_c(d, (w // 2, int(h * 0.52)), place.upper() if place else "-", font(int(230 * u)), rgb)
        of = res.get("of")
        if of:
            text_c(d, (w // 2, int(h * 0.65)), "of %s" % of, font(int(40 * u), "Regular"), (170, 170, 170))
        text_c(d, (w // 2, int(h * 0.76)), name, fit(name, int(w * 0.8), int(80 * u)), (240, 240, 240))
        if res.get("score") is not None:
            text_c(d, (w // 2, int(h * 0.86)), "SCORE  %s" % res["score"], font(int(48 * u), "SemiBold"),
                   (200, 200, 200))
        return im
    text_c(d, (w // 2, int(h * 0.47)), name, fit(name, int(w * 0.86), int(190 * u)), (245, 245, 245))
    line = seat_line(seat)
    if line:
        text_c(d, (w // 2, int(h * 0.60)), line, fit(line, int(w * 0.8), int(56 * u), "SemiBold"), rgb)
    if st == "launching":
        text_c(d, (w // 2, int(h * 0.78)), spaced("Launching", 2), font(int(72 * u)), rgb)
    elif st == "ingame":
        text_c(d, (w // 2, int(h * 0.78)), spaced("In game"), font(int(40 * u), "SemiBold"), (120, 120, 120))
    else:
        text_c(d, (w // 2, int(h * 0.78)), spaced("Stand by"), font(int(40 * u), "SemiBold"), (160, 160, 160))
    return im


# ------------------------------------------------------------ the other screens
def aux_screen(v, w, h):
    if v.get("test"):
        return test_pattern(w, h, "Pod %s - %s" % (v.get("num") or "?", v.get("label") or "screen"), v["test"])
    if v.get("identify"):
        return identify(w, h, v.get("num"), v.get("label") or "SCREEN")
    return backdrop(w, h, colour(v), 0.0 if not v.get("game") or v.get("state") == "idle" else 0.12)


def mfd_tile(v, i, w=640, h=480):
    """One MFD, grey, for its channel. 0 the game, 1 the pilot, 2 the ride,
    3 the state, 4 the pod."""
    im = Image.new("L", (w, h), 0)
    d = ImageDraw.Draw(im)
    num, st, seat = v.get("num"), v.get("state"), v.get("seat") or {}
    if v.get("identify"):
        text_c(d, (w // 2, h // 2 - 40), "POD %s" % (num or "?"), font(150), 255)
        text_c(d, (w // 2, h // 2 + 90), "MFD %d" % (i + 1), font(70, "SemiBold"), 200)
        return im
    if v.get("test"):
        for k in range(0, w, 40):
            d.line((k, 0, k, h), fill=90)
        for k in range(0, h, 40):
            d.line((0, k, w, k), fill=90)
        d.rectangle((0, 0, w - 1, h - 1), outline=255, width=4)
        text_c(d, (w // 2, h // 2), "MFD %d" % (i + 1), font(110), 255)
        return im
    if not num or not v.get("service", True) or st == "idle" or not v.get("game"):
        return im
    g = game(v["game"])
    d.rectangle((16, 16, w - 17, h - 17), outline=110, width=3)
    words = {0: g["short"] if g else "",
             1: (seat.get("pilot") or "").upper(),
             2: (seat.get("vehicle") or seat.get("mech") or "").upper(),
             3: {"selected": "AWAITING SETUP", "setup": "STAND BY", "launching": "LAUNCHING",
                 "ingame": "IN GAME", "ended": "MATCH OVER"}.get(st, ""),
             4: "POD %s" % num}[i]
    if i == 1 and not words:
        words = "NO PILOT"
    if words:
        text_c(d, (w // 2, h // 2), words, fit(words, w - 80, 120), 235)
    return im


def mfd_screen(v, w, h, tiles="L:R,L:G,L:B,R:R,R:G"):
    """The MFD card's picture: each MFD packed into its head's channel."""
    half = w // 2
    heads = [[Image.new("L", (half, h), 0) for _ in range(3)] for _ in range(2)]
    for i, t in enumerate([t.strip() for t in tiles.split(",") if len(t.strip()) >= 3][:6]):
        head = 1 if t[0].upper() == "R" else 0
        ch = "RGB".find(t[2].upper())
        if ch < 0:
            continue
        heads[head][ch] = mfd_tile(v, i, half, h)
    im = Image.new("RGB", (w, h))
    for head in (0, 1):
        im.paste(Image.merge("RGB", heads[head]), (head * half, 0))
    return im


def mfd_strip(v, n=5, tw=640, th=480, gap=24):
    """The MFDs one beside another, each as its own monochrome screen shows
    it - for development, where the packed card picture is unreadable."""
    im = Image.new("RGB", (n * tw + (n - 1) * gap, th), (28, 28, 28))
    for i in range(n):
        im.paste(Image.merge("RGB", [mfd_tile(v, i, tw, th)] * 3), (i * (tw + gap), 0))
    return im


def radar_screen(v, w, h, rotate=0):
    """640x480 drawn upright, then turned for a monitor on its side."""
    pw, ph = (h, w) if rotate in (90, 270) else (w, h)
    if v.get("identify") or v.get("test"):
        im = aux_screen(dict(v, label="RADAR"), pw, ph)
    else:
        im = aux_screen(v, pw, ph)
        if v.get("game") and v.get("state") not in ("idle", None) and v.get("num") and v.get("service", True):
            lg = logo(v["game"], int(pw * 0.8), int(ph * 0.3))
            if lg:
                im.paste(lg, ((pw - lg.width) // 2, (ph - lg.height) // 2), lg)
    if rotate == 90:
        im = im.transpose(Image.ROTATE_270)
    elif rotate == 270:
        im = im.transpose(Image.ROTATE_90)
    return im


def identify(w, h, num, label):
    im = Image.new("RGB", (w, h), (0, 0, 0))
    d = ImageDraw.Draw(im)
    amber = (255, 176, 0)
    d.rectangle((0, 0, w - 1, h - 1), outline=amber, width=max(4, h // 60))
    text_c(d, (w // 2, int(h * 0.42)), "POD %s" % (num or "?"), font(int(h * 0.30)), amber)
    text_c(d, (w // 2, int(h * 0.70)), label.upper(), fit(label.upper(), int(w * 0.85), int(h * 0.10), "SemiBold"),
           (255, 255, 255))
    return im


def test_pattern(w, h, label, kind):
    """bars: colour bars and a grey ramp; grid: a white grid and corners;
    white / red / green / blue: the whole screen one colour."""
    solid = {"white": (255, 255, 255), "red": (255, 0, 0), "green": (0, 255, 0), "blue": (0, 0, 255),
             "black": (0, 0, 0)}
    if kind in solid:
        return Image.new("RGB", (w, h), solid[kind])
    im = Image.new("RGB", (w, h), (0, 0, 0))
    d = ImageDraw.Draw(im)
    if kind == "grid":
        step = max(16, w // 32)
        for x in range(0, w, step):
            d.line((x, 0, x, h), fill=(110, 110, 110))
        for y in range(0, h, step):
            d.line((0, y, w, y), fill=(110, 110, 110))
        d.rectangle((0, 0, w - 1, h - 1), outline=(255, 255, 255), width=3)
        d.line((0, 0, w, h), fill=(255, 255, 255), width=2)
        d.line((0, h, w, 0), fill=(255, 255, 255), width=2)
    else:
        bars = [(255, 255, 255), (255, 255, 0), (0, 255, 255), (0, 255, 0), (255, 0, 255), (255, 0, 0),
                (0, 0, 255), (0, 0, 0)]
        bw = w / len(bars)
        for i, c in enumerate(bars):
            d.rectangle((int(i * bw), 0, int((i + 1) * bw), int(h * 0.7)), fill=c)
        for x in range(w):
            g = x * 255 // max(1, w - 1)
            d.line((x, int(h * 0.7), x, h), fill=(g, g, g))
    f = fit(label, int(w * 0.8), max(12, h // 12), "SemiBold")
    tw = f.getlength(label)
    d.rectangle((w // 2 - tw / 2 - 16, h * 0.5 - h // 14, w // 2 + tw / 2 + 16, h * 0.5 + h // 14), fill=(0, 0, 0))
    text_c(d, (w // 2, h // 2), label, f, (255, 255, 255))
    return im


# ------------------------------------------------------------ the plasma sign
PLASMA_W, PLASMA_H = 128, 32


def _dots(im, x, y, text, big=False):
    """Text in the sign's own 5x7 font (10x14 when big); returns the width."""
    px = im.load()
    for ch in text:
        c = ord(ch)
        g = FONT5X7[c - 0x20] if 0x20 <= c <= 0x7E else FONT5X7[ord("?") - 0x20]
        for col in range(5):
            for row in range(7):
                if g[col] >> row & 1:
                    for dx in range(2 if big else 1):
                        for dy in range(2 if big else 1):
                            xx, yy = x + col * (2 if big else 1) + dx, y + row * (2 if big else 1) + dy
                            if 0 <= xx < PLASMA_W and 0 <= yy < PLASMA_H:
                                px[xx, yy] = 1
        x += 12 if big else 6
    return x


def _centre(im, y, text, big=False):
    w = len(text) * (12 if big else 6) - (2 if big else 1)
    if w > PLASMA_W and big:
        return _centre(im, y + 3, text, False)
    _dots(im, max(0, (PLASMA_W - w) // 2), y, text[:PLASMA_W // 6], big)


def plasma(v):
    """The sign: 128x32, mode "1"."""
    im = Image.new("1", (PLASMA_W, PLASMA_H), 0)
    st, num, seat = v.get("state"), v.get("num"), v.get("seat") or {}
    if v.get("identify") or v.get("test"):
        if v.get("test"):
            d = ImageDraw.Draw(im)
            d.rectangle((0, 0, PLASMA_W - 1, PLASMA_H - 1), outline=1)
            d.line((0, 0, PLASMA_W - 1, PLASMA_H - 1), fill=1)
            d.line((0, PLASMA_H - 1, PLASMA_W - 1, 0), fill=1)
        else:
            _centre(im, 2, "POD %s" % (num or "?"), True)
            _centre(im, 22, "PLASMA SIGN")
        return im
    if not num or not v.get("service", True) or st == "idle" or not v.get("game"):
        return im
    pilot = (seat.get("pilot") or "")[:20]
    if st == "selected" or not pilot:
        g = game(v["game"])
        _centre(im, 9, g["short"] if g else "", True)
        return im
    if st == "ended":
        res = v.get("result") or {}
        _centre(im, 1, pilot)
        line = "%s  %s" % (ordinal(res.get("place")).upper(), res.get("score", ""))
        _centre(im, 14, line.strip(), True)
        return im
    _centre(im, 4, pilot, True)
    _centre(im, 23, {"setup": "STAND BY", "launching": "LAUNCHING", "ingame": ""}.get(st, ""))
    return im


def plasma_preview(dots, scale=6):
    """The sign as it looks: lit dots orange, unlit a faint glow (the
    Firestorm shim's colours)."""
    on, off = (255, 122, 26), (42, 14, 4)
    w, h = dots.size
    im = Image.new("RGB", (w * scale, h * scale), (0, 0, 0))
    d = ImageDraw.Draw(im)
    px = dots.load()
    r = scale * 0.42
    for y in range(h):
        for x in range(w):
            cx, cy = x * scale + scale / 2, y * scale + scale / 2
            d.ellipse((cx - r, cy - r, cx + r, cy + r), fill=on if px[x, y] else off)
    return im
