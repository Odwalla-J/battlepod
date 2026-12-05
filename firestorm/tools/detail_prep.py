"""detail_prep.py - the ground's detail textures for the shim's renderer ([d3d11] ground_detail).

  python detail_prep.py TILES OUT

TILES  a folder of material tiles (mw4hook's Content\\TexturesHD\\composttexture: MW4's own terrain
       materials, upscaled to 1024x1024)
OUT    the shim's detail folder (game\\d3d11\\detail)

Each chosen tile becomes a detail map: its fine variation alone - the tile over a wide blur of
itself (wrapped round, the tile repeats) - stored halved (1.0 -> 128), so that multiplying the
ground by it adds grain without changing the ground's colour. detail.txt lists them in order with
each tile's average colour, by which the shader picks the materials for a piece of ground.
"""
import os
import sys

import numpy as np
from PIL import Image, ImageFilter

SIZE = 512
SIGMA = 20          # the blur (pixels at SIZE): what is wider than this is the ground's own colour
TARGET = 0.16       # the detail's strength (RMS of the ratio's departure from 1), the same for each

MATERIALS = [       # (tile, what it stands for)
    ('trop01_color_grass2_act', 'grass'),
    ('scrub01_color_browngrass_active', 'dry grass'),
    ('arctic01_color_deadgrass_active', 'dirt'),
    ('scrub04_color_sand', 'sand'),
    ('v grey-rock', 'grey rock'),
    ('arctic01_color_snow_active', 'snow'),
    ('eaton01_color_gravel_active', 'gravel'),
    ('alpine02_color_rockyterrain1_active', 'brown rock'),
]


def blur_wrapped(a, sigma):
    p = int(sigma * 3)
    big = np.pad(a, ((p, p), (p, p), (0, 0)), mode='wrap').round().clip(0, 255).astype(np.uint8)
    out = np.asarray(Image.fromarray(big, 'RGB').filter(ImageFilter.GaussianBlur(sigma)), dtype=np.float32)
    return out[p:-p, p:-p]


def main():
    if len(sys.argv) < 3:
        print(__doc__)
        return 1
    tiles, out = sys.argv[1:3]
    os.makedirs(out, exist_ok=True)
    lines = []
    for k, (name, what) in enumerate(MATERIALS):
        im = Image.open(os.path.join(tiles, name + '.png')).convert('RGB').resize((SIZE, SIZE), Image.LANCZOS)
        a = np.asarray(im, dtype=np.float32)
        ratio = (a + 4) / (blur_wrapped(a, SIGMA) + 4)
        rms = float(np.sqrt(((ratio - 1) ** 2).mean()))
        ratio = 1 + (ratio - 1) * min(TARGET / max(rms, 1e-3), 4.0)	# every material as grainy
        ratio = np.clip(ratio, 0, 1.99)
        Image.fromarray((ratio * 128).round().clip(0, 255).astype(np.uint8)).save(os.path.join(out, '%02d.png' % k))
        mean = a.reshape(-1, 3).mean(0) / 255
        lines.append('%02d.png %.3f %.3f %.3f %s' % (k, mean[0], mean[1], mean[2], what))
        print(lines[-1], 'detail rms %.3f' % float(np.sqrt(((ratio - 1) ** 2).mean())))
    with open(os.path.join(out, 'detail.txt'), 'w') as f:
        f.write('\n'.join(lines) + '\n')
    return 0


if __name__ == '__main__':
    sys.exit(main())
