"""esrgan_prep.py - textures padded for Real-ESRGAN, and the results trimmed back.

  python esrgan_prep.py pad   SRC_DIR PAD_DIR [names.txt]   each picture grown by a wrap-around border
  python esrgan_prep.py trim  UP_DIR  OUT_DIR SCALE          the border cut away again (SCALE x PAD)
  python esrgan_prep.py finish SRC_DIR TRIM_DIR OUT_DIR [skip.txt]   corrected and saved for the shim

finish: what the upscale lost of the original (measured at the original's size: the upscale shrunk
back, taken from the original) is added back, upsampled (back-projection) - Real-ESRGAN smooths fine
grain (grass, gravel, 16-bit dither) away, this returns it and leaves a faithful upscale as it was.
Pictures larger than MAXW are shrunk to it (video memory); near-flat textures are skipped (nothing to
gain); opaque ones are saved as JPEG, others PNG. Names in skip.txt (first column) are left out.

A texture the game repeats across a surface has edges that meet; upscaled on its own the
edges no longer match and a seam shows. Upscaled with a border copied from its own opposite
edges, its inside is computed as if it repeated, and the border is then dropped.
The alpha channel is kept: upscaled the same way (Real-ESRGAN carries alpha through).
"""
import os
import sys

import numpy as np
from PIL import Image, ImageFilter

PAD = 16
MAXW = 1024
FLAT = 1.0          # fine detail (RMS against a blur) below which a texture is not worth replacing


def pad(src, dst, names=None):
    os.makedirs(dst, exist_ok=True)
    fs = names or sorted(f for f in os.listdir(src) if f.lower().endswith('.png'))
    bad = 0
    for f in fs:
        try:
            im = Image.open(os.path.join(src, f)).convert('RGBA')
        except Exception:               # (a dump cut short: the game stopped while it was written)
            bad += 1
            continue
        w, h = im.size
        p = min(PAD, w // 2, h // 2)
        big = Image.new('RGBA', (w + 2 * p, h + 2 * p))
        for dx in (-1, 0, 1):
            for dy in (-1, 0, 1):
                big.paste(im, (p + dx * w, p + dy * h))
        big.save(os.path.join(dst, f))
    print('padded', len(fs) - bad, 'unreadable', bad)


def trim(src, dst, scale):
    os.makedirs(dst, exist_ok=True)
    n = 0
    for f in sorted(os.listdir(src)):
        if not f.lower().endswith('.png'):
            continue
        im = Image.open(os.path.join(src, f))
        W, H = im.size
        w0, h0 = W // scale, H // scale
        # the original size from the name (<hash>_<w>x<h>.png): the padding is what is left over
        try:
            w, h = (int(x) for x in f[:-4].rsplit('_', 1)[1].split('x'))
        except ValueError:
            w, h = w0, h0
        p = (w0 - w) // 2
        im.crop((p * scale, p * scale, (p + w) * scale, (p + h) * scale)).save(os.path.join(dst, f))
        n += 1
    print('trimmed', n)


def detail(im):
    a = np.asarray(im, dtype=np.float32)
    b = np.asarray(im.filter(ImageFilter.GaussianBlur(1.0)), dtype=np.float32)
    return float(np.sqrt(np.mean((a - b) ** 2)))


def finish(src, up, dst, skip=()):
    os.makedirs(dst, exist_ok=True)
    n = flat = 0
    for f in sorted(os.listdir(up)):
        if not f.lower().endswith('.png') or f[:-4] in skip:
            continue
        o = Image.open(os.path.join(src, f)).convert('RGBA')
        orgb = o.convert('RGB')
        if detail(orgb) < FLAT:
            flat += 1
            continue
        u = Image.open(os.path.join(up, f)).convert('RGBA')
        U = np.asarray(u, dtype=np.float32).copy()
        a = np.asarray(orgb, dtype=np.float32)
        dn = np.asarray(u.convert('RGB').resize(o.size, Image.BOX), dtype=np.float32)
        res = a - dn
        for c in range(3):
            U[..., c] += np.asarray(Image.fromarray(res[..., c]).resize(u.size, Image.BICUBIC))
        out = Image.fromarray(np.clip(U, 0, 255).astype(np.uint8), 'RGBA')
        if out.size[0] > MAXW or out.size[1] > MAXW:
            k = MAXW / max(out.size)
            out = out.resize((int(out.size[0] * k), int(out.size[1] * k)), Image.LANCZOS)
        name = f[:-4]
        if np.asarray(o)[..., 3].min() == 255:
            out.convert('RGB').save(os.path.join(dst, name + '.jpg'), quality=92)
        else:
            out.save(os.path.join(dst, name + '.png'))
        n += 1
    print('finished', n, 'skipped as flat', flat)


if __name__ == '__main__':
    if len(sys.argv) >= 4 and sys.argv[1] == 'pad':
        names = None
        if len(sys.argv) > 4:
            names = [l.strip() for l in open(sys.argv[4]) if l.strip()]
        pad(sys.argv[2], sys.argv[3], names)
    elif len(sys.argv) >= 5 and sys.argv[1] == 'trim':
        trim(sys.argv[2], sys.argv[3], int(sys.argv[4]))
    elif len(sys.argv) >= 5 and sys.argv[1] == 'finish':
        skip = set()
        if len(sys.argv) > 5:
            skip = {l.split('	')[0].strip() for l in open(sys.argv[5]) if l.strip()}
        finish(sys.argv[2], sys.argv[3], sys.argv[4], skip)
    else:
        print(__doc__)
