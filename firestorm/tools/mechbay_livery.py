#!/usr/bin/env python3
"""mechbay_livery: the game's camo patterns, unit emblems and 'Mech skins, out of resource\\textures.mw4
(mw4pack.py), for the Mech Bay - into <game>\\profiles\\mechbay\\:
  livery\\camo_NN.jpg   the console's camo NN (1-16): textures\\skin<n-1 in hex>0.tga, 512 x 512
  livery\\unit_NN.png   the console's unit NN (1-17): textures\\stockdecals\\decal_XX.tga, 64 x 64 with alpha
  bases\\<name>.png     every 'Mech skin, textures\\@a<name>0.tga: the skin's own picture in RGB and in
                       alpha how much of it shows over the camo -
                           painted = alpha * skin + (1 - alpha) * camo   (the camo tiled 1:1 on the skin)
                       as the game paints a 'Mech (worked out against a captured, painted skin: 1% off)
  bases\\index.json     their 16 x 16 thumbnails, to tell which skin a captured model wears (mech2gltf.py)

usage: mechbay_livery.py --game C:\\path\\to\\MW4 [--redo]
"""
import argparse
import io
import json
import os
import re
import sys

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from mw4pack import Pack  # noqa: E402

CAMO = '0123456789abcdef'                       # camo n: skin<CAMO[n-1]>0.tga
UNIT = [3, 4, 2, 5, 6, 9, 50, 10, 11, 12, 16, 20, 21, 22, 24, 27, 48]   # unit n: decal_<UNIT[n-1]>.tga (matched by eye)


def tga(pack, name):
    return Image.open(io.BytesIO(pack.get(name)))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--game', required=True)
    ap.add_argument('--redo', action='store_true')
    a = ap.parse_args()
    out = os.path.join(a.game, 'profiles', 'mechbay')
    liv, bases = os.path.join(out, 'livery'), os.path.join(out, 'bases')
    os.makedirs(liv, exist_ok=True)
    os.makedirs(bases, exist_ok=True)
    pack = Pack(os.path.join(a.game, 'resource', 'textures.mw4'))
    for n, c in enumerate(CAMO, 1):
        f = os.path.join(liv, 'camo_%02d.jpg' % n)
        if a.redo or not os.path.exists(f):
            tga(pack, 'textures\\skin%s0.tga' % c).convert('RGB').save(f, quality=92)
    for n, d in enumerate(UNIT, 1):
        f = os.path.join(liv, 'unit_%02d.png' % n)
        if a.redo or not os.path.exists(f):
            tga(pack, 'textures\\stockdecals\\decal_%02d.tga' % d).convert('RGBA').save(f, optimize=True)
    print('livery: %d camos, %d units' % (len(CAMO), len(UNIT)))
    idx_f = os.path.join(bases, 'index.json')
    try:
        index = json.load(open(idx_f))
    except (OSError, ValueError):
        index = {}
    names = [n for n in pack.names(r'^textures\\@a[^\\]*0\.tga$')]
    for nm in names:
        key = re.match(r'^textures\\@a(.*)0\.tga$', nm, re.I).group(1).lower()
        f = os.path.join(bases, key + '.png')
        if key in index and os.path.exists(f) and not a.redo:
            continue
        im = tga(pack, nm)
        if im.mode != 'RGBA':                  # a skin without a camo mask: all its own
            im = im.convert('RGB').convert('RGBA')
        im.save(f, optimize=True)
        t = im.convert('RGB').resize((16, 16), Image.BOX)
        index[key] = {'size': list(im.size), 'thumb': list(t.tobytes())}
        print('skin', key, im.size, flush=True)
    json.dump(index, open(idx_f, 'w'))
    print('skins: %d' % len(index))


if __name__ == '__main__':
    main()
