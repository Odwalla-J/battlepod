"""Draws the app's metal and icon - res/drawable-* - from noise and lines: no game art.

    python android/art.py          (needs numpy and Pillow; only to change them)"""
import math
import os

import numpy as np
from PIL import Image, ImageDraw, ImageFilter

RES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "res")
W, H = 720, 1440
r = np.random.default_rng(7)


def noise(cell):
    s = r.random((H // cell + 3, W // cell + 3)) * 255
    return np.asarray(Image.fromarray(s.astype("uint8")).resize((W, H), Image.BICUBIC), float) / 255


def fbm(c):
    return sum(noise(max(1, c >> i)) * .5 ** i for i in range(5)) / 1.94


def metal():                    # (the console's: teslatech/tools/plates.py)
    g = Image.fromarray((r.random((300, 2400)) * 255).astype("uint8")).resize((2400, 2400), Image.BICUBIC)
    g = g.filter(ImageFilter.GaussianBlur(.8)).rotate(32, Image.BICUBIC).crop((800, 440, 800 + W, 440 + H))
    y, x = np.mgrid[0:H, 0:W]
    lum = 66 + (fbm(260) - .5) * 62 + (fbm(50) - .5) * 24 + (np.asarray(g, float) / 255 - .5) * 26 + (r.random((H, W)) - .5) * 7 - 16 * y / H
    rgb = np.stack([lum * .93, lum * 1.06, lum * .80], -1)
    d = np.minimum.reduce([np.hypot(x - cx, (y - cy) * 1.1) for cx, cy in ((0, 0), (W, 0), (W, H), (0, H * .72))])
    k = np.clip((1 - d / 250) * 1.25 + (fbm(44) - .5) * 2.2 - .25, 0, 1)[..., None]
    rgb = rgb * (1 - k) + np.stack([lum * 1.45, lum * .78, lum * .42], -1) * k
    im = Image.fromarray(np.clip(rgb, 0, 255).astype("uint8"))
    im.save(os.path.join(RES, "drawable-nodpi", "metal.jpg"), quality=84, optimize=True)


def icon():                     # 108 dp, the middle 66 always seen: the radar in a hazard ring
    n, k = 1296, 12
    im = Image.new("RGBA", (n, n))
    dr = ImageDraw.Draw(im)
    c = n / 2

    def disc(rad, fill):
        dr.ellipse([c - rad * k, c - rad * k, c + rad * k, c + rad * k], fill=fill)
    disc(33, (12, 14, 10, 255))
    for a in range(0, 360, 30):
        dr.pieslice([c - 32 * k, c - 32 * k, c + 32 * k, c + 32 * k], a, a + 15, fill=(214, 194, 60, 255))
    disc(26, (12, 14, 10, 255))
    disc(24.5, (5, 26, 18, 255))
    sweep = Image.new("RGBA", (n, n))
    sd = ImageDraw.Draw(sweep)
    for a in range(70):
        sd.pieslice([c - 24.5 * k, c - 24.5 * k, c + 24.5 * k, c + 24.5 * k], -110 + a, -108 + a, fill=(56, 224, 74, 6 + 2 * a))
    im.alpha_composite(sweep)
    for rad in (8, 16, 24):
        dr.ellipse([c - rad * k, c - rad * k, c + rad * k, c + rad * k], outline=(64, 160, 96, 255), width=9)
    for x0, y0, x1, y1 in ((-24, 0, 24, 0), (0, -24, 0, 24)):
        dr.line([c + x0 * k, c + y0 * k, c + x1 * k, c + y1 * k], fill=(64, 160, 96, 255), width=9)
    t = math.radians(-52)
    x, y = c + math.cos(t) * 13.5 * k, c + math.sin(t) * 13.5 * k
    dr.rectangle([x - 3.6 * k, y - 3.6 * k, x + 3.6 * k, y + 3.6 * k], fill=(255, 122, 16, 255))
    dr.polygon([(c, c - 5 * k), (c + 4 * k, c + 4.4 * k), (c - 4 * k, c + 4.4 * k)], fill=(90, 240, 110, 255))
    im.resize((324, 324), Image.LANCZOS).save(os.path.join(RES, "drawable-xxhdpi", "icon_front.png"), optimize=True)


metal()
icon()
