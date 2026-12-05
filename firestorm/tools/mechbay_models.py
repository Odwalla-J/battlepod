#!/usr/bin/env python3
"""mechbay_models: every chassis captured (mechcap.py) into the Mech Bay's models -
<game>\\profiles\\mechbay\\models\\<chassis>.glb (mechbay.model_name) - and a contact sheet of them
(front and three-quarter views, glbview.py) to look over.

usage: mechbay_models.py --game C:\\path\\to\\MW4 [--sheet sheet.png] [--redo]
"""
import argparse
import math
import os
import re
import subprocess
import sys

import numpy as np
from PIL import Image, ImageDraw

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, '..', 'launcher'))
sys.path.insert(0, HERE)
from fslauncher import CHASSIS  # noqa: E402
from mechbay import model_name  # noqa: E402
import glbview  # noqa: E402


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--game', required=True)
    ap.add_argument('--sheet')
    ap.add_argument('--redo', action='store_true')
    a = ap.parse_args()
    out = os.path.join(a.game, 'profiles', 'mechbay', 'models')
    os.makedirs(out, exist_ok=True)
    caps = os.listdir(os.path.join(a.game, 'mlrcap'))
    tiles = []
    for ch in CHASSIS:
        tag = re.sub(r"[^A-Za-z0-9_.-]+", "_", ch)
        if not any(re.match(re.escape(tag) + r'-\d+\.txt$', f) for f in caps):
            continue
        glb = os.path.join(out, model_name(ch) + '.glb')
        if a.redo or not os.path.exists(glb):
            r = subprocess.run([sys.executable, os.path.join(HERE, 'mech2gltf.py'), '--game', a.game, '--tag', tag,
                                '--out', glb], capture_output=True, text=True)
            lines = (r.stdout + r.stderr).strip().splitlines()
            print('%-16s %s' % (ch, ' | '.join(lines[-3:])), flush=True)
            if r.returncode:
                continue
        if a.sheet:
            camo = os.path.join(a.game, 'profiles', 'mechbay', 'livery', 'camo_04.jpg')
            camo = np.asarray(Image.open(camo).convert('RGB'), np.float32) / 255 if os.path.exists(camo) else None
            prims = glbview.load(glb, camo)
            v = np.concatenate([glbview.render(prims, y, 160) for y in (0, math.pi * 0.25)], 1)
            im = Image.fromarray(v)
            ImageDraw.Draw(im).text((4, 2), ch, fill=(255, 200, 110))
            tiles.append(im)
    if a.sheet and tiles:
        cols = 4
        w, h = tiles[0].size
        sheet = Image.new('RGB', (w * cols, h * math.ceil(len(tiles) / cols)), (20, 20, 20))
        for k, t in enumerate(tiles):
            sheet.paste(t, ((k % cols) * w, (k // cols) * h))
        sheet.save(a.sheet)
        print('sheet: %d models' % len(tiles))


if __name__ == '__main__':
    main()
