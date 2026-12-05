"""hdmatch.py - match a pack of upscaled textures (mw4hook's Content\\TexturesHD) to the
textures Firestorm draws, and install them for the shim's renderer.

The shim names a texture by what it holds (an FNV-1a hash of its pixels and its size,
d3d11\\dump\\<hash>_<w>x<h>.png with [d3d11] texture_dump = 1) and draws a picture
d3d11\\textures\\<that name>.<ext> in its place. The pack names its pictures by the game's
paths instead. So: every picture of the pack is shrunk to the size of the game's texture it
was made from (a quarter for a 4x upscale) and compared with every dumped texture of that
size; the closest, if close enough, is it.

  python hdmatch.py PACK DUMP OUT [--dry]

PACK  a folder of pictures (searched recursively)
DUMP  the shim's dump folder (game\\d3d11\\dump)
OUT   the shim's textures folder (game\\d3d11\\textures); matches are copied there
Writes OUT\\hdmatch.txt: one line per match (texture name, pack picture, error).
"""
import os
import shutil
import sys

import numpy as np
from PIL import Image

EXTS = ('.png', '.jpg', '.jpeg', '.tga', '.bmp', '.tif', '.tiff')
SIG = 16            # fingerprint size
CUT = 12.0          # largest RMS error (0..255) taken for a match, at the dump's size
SCALES = (4, 2, 8, 1)


def load_rgb(path, size=None):
    im = Image.open(path).convert('RGB')
    if size and im.size != size:
        im = im.resize(size, Image.LANCZOS)
    return np.asarray(im, dtype=np.float32)


def sig(a):
    h, w, _ = a.shape
    im = Image.fromarray(a.astype(np.uint8)).resize((SIG, SIG), Image.BOX)
    return np.asarray(im, dtype=np.float32).reshape(-1)


def main():
    if len(sys.argv) < 4:
        print(__doc__)
        return 1
    pack, dump, out = sys.argv[1:4]
    dry = '--dry' in sys.argv
    dumps = {}          # (w, h) -> [(name, sig, path)]
    for f in os.listdir(dump):
        if not f.lower().endswith('.png') or '_' not in f:
            continue
        name = f[:-4]
        try:
            w, h = (int(x) for x in name.rsplit('_', 1)[1].split('x'))
        except ValueError:
            continue
        p = os.path.join(dump, f)
        try:
            a = load_rgb(p)
        except OSError:
            continue
        dumps.setdefault((w, h), []).append((name, sig(a), p))
    print('dumped textures:', sum(len(v) for v in dumps.values()), 'in', len(dumps), 'sizes')
    pics = [os.path.join(r, f) for r, _, fs in os.walk(pack) for f in fs if f.lower().endswith(EXTS)]
    print('pack pictures:', len(pics))
    os.makedirs(out, exist_ok=True)
    taken = {}          # texture name -> (error, pack picture)
    for n, p in enumerate(pics):
        try:
            with Image.open(p) as im:
                pw, ph = im.size
        except OSError:
            continue
        best = None
        for s in SCALES:
            if pw % s or ph % s:
                continue
            size = (pw // s, ph // s)
            cands = dumps.get(size)
            if not cands:
                continue
            small = load_rgb(p, size)
            ps = sig(small)
            order = sorted(cands, key=lambda c: float(np.mean((c[1] - ps) ** 2)))[:4]
            for name, _, dp in order:
                err = float(np.sqrt(np.mean((load_rgb(dp) - small) ** 2)))
                if best is None or err < best[0]:
                    best = (err, name)
            if best and best[0] < CUT:
                break
        if best and best[0] < CUT and (best[1] not in taken or best[0] < taken[best[1]][0]):
            taken[best[1]] = (best[0], p)
        if (n + 1) % 100 == 0:
            print(n + 1, 'pictures,', len(taken), 'matched')
    lines = []
    for name, (err, p) in sorted(taken.items()):
        ext = os.path.splitext(p)[1].lower()
        dst = os.path.join(out, name + ext)
        if not dry:
            shutil.copyfile(p, dst)
        lines.append('%s\t%s\t%.2f' % (name, os.path.relpath(p, pack), err))
    if not dry:
        with open(os.path.join(out, 'hdmatch.txt'), 'w') as f:
            f.write('\n'.join(lines) + '\n')
    print('matched', len(taken), 'of', len(pics), 'pack pictures' + (' (dry run)' if dry else ''))
    return 0


if __name__ == '__main__':
    sys.exit(main())
