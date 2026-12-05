#!/usr/bin/env python3
"""mechbay_hd: the Mech Bay's skins and camos at twice the size (1024 x 1024), for a crisper bay.

Each picture's colour is upscaled x4 by Real-ESRGAN (realesrgan-x4plus, on the GPU), wrapped round
first (camos tile, and a skin's edges then match its far side, as the game's sampler wraps), brought
down to 1024 and set back on the original's colours (the upscale's own shifts taken out, low
frequencies from the original); a skin's alpha - its camo mask, smooth - is upscaled plainly.

  <game>\\profiles\\mechbay\\bases\\*.png     -> bases_hd\\*.png   (mech2gltf.py puts these in the models)
  <game>\\profiles\\mechbay\\livery\\camo_*.jpg -> livery_hd\\       (the bay paints with these)

usage: mechbay_hd.py --game C:\\path\\to\\MW4 --esrgan C:\\path\\to\\realesrgan-ncnn-vulkan.exe [--redo]
Run it with the game closed: Real-ESRGAN wants the GPU.
"""
import argparse
import glob
import os
import shutil
import subprocess
import sys

import numpy as np
from PIL import Image, ImageFilter

PAD = 16
OUT = 1024


def correct(hd, orig):
    """hd (OUT x OUT, float RGB) with orig's (smaller) low frequencies: hd + up(orig - down(hd))."""
    h, w = orig.shape[:2]
    down = np.asarray(Image.fromarray(np.clip(hd, 0, 255).astype(np.uint8)).resize((w, h), Image.BOX), np.float32)
    diff = Image.fromarray(np.clip(orig - down + 128, 0, 255).astype(np.uint8)).filter(ImageFilter.GaussianBlur(1.0))
    up = np.asarray(diff.resize(hd.shape[1::-1], Image.BICUBIC), np.float32) - 128
    return np.clip(hd + up, 0, 255)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--game', required=True)
    ap.add_argument('--esrgan', required=True)
    ap.add_argument('--redo', action='store_true')
    ap.add_argument('--work')
    a = ap.parse_args()
    mb = os.path.join(a.game, 'profiles', 'mechbay')
    jobs = []                                       # (source, destination, has alpha)
    for f in sorted(glob.glob(os.path.join(mb, 'bases', '*.png'))):
        jobs.append((f, os.path.join(mb, 'bases_hd', os.path.basename(f)), True))
    for f in sorted(glob.glob(os.path.join(mb, 'livery', 'camo_*.jpg'))):
        jobs.append((f, os.path.join(mb, 'livery_hd', os.path.basename(f)), False))
    if not a.redo:
        jobs = [j for j in jobs if not os.path.exists(j[1])]
    print('to upscale: %d' % len(jobs), flush=True)
    if not jobs:
        return
    work = a.work or os.path.join(mb, 'hd_work')
    src, dst = os.path.join(work, 'in'), os.path.join(work, 'up')
    for d in (src, dst):
        shutil.rmtree(d, ignore_errors=True)
        os.makedirs(d)
    for k, (f, out, alpha) in enumerate(jobs):
        rgb = np.asarray(Image.open(f).convert('RGB'))
        Image.fromarray(np.pad(rgb, ((PAD, PAD), (PAD, PAD), (0, 0)), mode='wrap')).save(os.path.join(src, '%04d.png' % k))
    env = dict(os.environ, VK_LOADER_LAYERS_DISABLE='~implicit~')
    r = subprocess.run([a.esrgan, '-i', src, '-o', dst, '-n', 'realesrgan-x4plus', '-s', '4', '-f', 'png'], env=env)
    if r.returncode:
        sys.exit('Real-ESRGAN failed (%d)' % r.returncode)
    for k, (f, out, alpha) in enumerate(jobs):
        up = Image.open(os.path.join(dst, '%04d.png' % k)).convert('RGB')
        im = Image.open(f)
        w, h = im.size
        up = up.crop((PAD * 4, PAD * 4, PAD * 4 + w * 4, PAD * 4 + h * 4)).resize((OUT, OUT * h // w), Image.LANCZOS)
        rgb = correct(np.asarray(up, np.float32), np.asarray(im.convert('RGB'), np.float32)).astype(np.uint8)
        os.makedirs(os.path.dirname(out), exist_ok=True)
        if alpha:
            al = np.asarray(im.convert('RGBA').getchannel('A').resize(up.size, Image.LANCZOS))
            Image.fromarray(np.dstack([rgb, al])).save(out, optimize=True)
        else:
            Image.fromarray(rgb).save(out, quality=92)
        print(os.path.basename(out), flush=True)
    shutil.rmtree(work, ignore_errors=True)


if __name__ == '__main__':
    main()
