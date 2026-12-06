"""edgefix.py TEXDIR [--orig DUMPDIR] [--fix BACKUPDIR] - find (and mend) replacement pictures whose outermost rows or
columns are off: Real-ESRGAN brightens or darkens the last 1-3 pixels at an image's border, and where two
sky panels (or any clamped picture) meet, that shows as a thin light line with dark shoulders (Reduex's sky,
6 December 2026).

An edge is off when its outer pixels differ from the next ones in by much more than the picture varies
across the same distance further in, and (with --orig, the game's own pictures as dumped) the original has
no such step at that edge. Mending: the outer 3 pixels of that edge take the 4th pixel's values
(a 1024-pixel picture loses 3 pixels of detail at that edge). Each mended file is first copied to BACKUPDIR.
"""
import sys, os, shutil
import numpy as np
from PIL import Image

K = 3          # outer pixels replaced
RATIO = 3.0    # outer step this many times the inner variation ...
FLOOR = 3.0    # ... and at least this many levels (0-255, mean over the edge)


def edge_steps(a):
    """per edge (top, bottom, left, right): (outer step, inner variation) - mean abs differences"""
    out = {}
    for name, e in (('top', a), ('bottom', a[::-1]), ('left', a.transpose(1, 0, 2)), ('right', a.transpose(1, 0, 2)[::-1])):
        outer = np.abs(e[0:K] - e[K]).max(axis=0).mean()        # the worst of the outer K against the K-th
        inner = np.abs(e[K + 1:K + 4] - e[K]).max(axis=0).mean()  # the next 3 against it
        out[name] = (outer, inner)
    return out


def orig_steps(o):
    """per edge, the original's own step from its outer pixel to the next one in"""
    out = {}
    for name, e in (('top', o), ('bottom', o[::-1]), ('left', o.transpose(1, 0, 2)), ('right', o.transpose(1, 0, 2)[::-1])):
        out[name] = np.abs(e[0] - e[1]).mean()
    return out


def bad_edges(a, o=None):
    """off edges; with the original picture o, only those the original does not have (a real border stays)"""
    st = edge_steps(a)
    os_ = orig_steps(o) if o is not None else None
    return [n for n, (ou, i) in st.items() if ou > FLOOR and ou > RATIO * max(i, 0.5)
            and (os_ is None or os_[n] < 0.5 * ou)]


def mend(a, edges):
    a = a.copy()
    for n in edges:
        if n == 'top': a[0:K] = a[K]
        elif n == 'bottom': a[-K:] = a[-K - 1]
        elif n == 'left': a[:, 0:K] = a[:, K:K + 1]
        else: a[:, -K:] = a[:, -K - 1:-K]
    return a


def main():
    d = sys.argv[1]
    od = sys.argv[sys.argv.index('--orig') + 1] if '--orig' in sys.argv else None
    fix = '--fix' in sys.argv
    bk = sys.argv[sys.argv.index('--fix') + 1] if fix else None
    if fix: os.makedirs(bk, exist_ok=True)
    n = nbad = 0
    for f in sorted(os.listdir(d)):
        if not f.lower().endswith(('.png', '.jpg', '.jpeg')): continue
        p = os.path.join(d, f)
        im = Image.open(p)
        if im.width < 32 or im.height < 32: continue
        mode = im.mode
        a = np.asarray(im.convert('RGBA' if 'A' in mode else 'RGB')).astype(np.float32)
        n += 1
        o = None
        if od:
            q = os.path.join(od, os.path.splitext(f)[0] + '.png')
            if not os.path.exists(q): continue      # no original to judge by: leave it
            o = np.asarray(Image.open(q).convert(im.convert('RGBA' if 'A' in mode else 'RGB').mode)).astype(np.float32)
        b = bad_edges(a, o)
        if not b: continue
        nbad += 1
        print(f, ','.join(b), flush=True)
        if fix:
            shutil.copy2(p, os.path.join(bk, f))
            m = np.clip(mend(a, b) + 0.5, 0, 255).astype(np.uint8)
            o = Image.fromarray(m, 'RGBA' if a.shape[2] == 4 else 'RGB')
            if f.lower().endswith('.png'): o.save(p)
            else: o.save(p, quality=95)
    print(f'# {nbad} of {n} pictures with an off edge', flush=True)


if __name__ == '__main__':
    main()
