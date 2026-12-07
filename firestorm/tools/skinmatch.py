#!/usr/bin/env python3
"""skinmatch.py - the table the shim names a painted 'Mech texture with (the radar's HD flipbook).

    python skinmatch.py --game <MW4 folder>

The game paints a 'Mech's skin at load: painted = a * skin + (1 - a) * camo (the camo tiled 1:1 on the
skin - MECH-BAY-HANDBOOK.md), into one opaque texture with no name. The shim (src/r11flip.c) reduces such
a texture to 64x64 and finds the skin and camo that paint it - so it can paint it again from the HD skins
(profiles\\mechbay\\bases_hd) and camos (livery_hd). This writes what it compares against, from
profiles\\mechbay\\bases (tools\\mechbay_livery.py) and livery:

    profiles\\mechbay\\skinmatch.bin
      "SKM1", u32 skins, u32 camos, u32 N (64)
      each skin: 8 bytes its code (zero padded), then N*N * (R, G, B, A): the 8x8 blocks' mean of a*skin
                 (premultiplied) and of a
      each camo: u32 its number (1-16), then N*N * (R, G, B): the blocks' mean

A painted texture's block then is about a*skin + (1 - a) * camo; the closest pair wins (tried on a
dumped Chimera in camo 1: 2.8 against 22.8 for the next).
"""
import argparse
import os
import struct

import numpy as np
from PIL import Image

N = 64


def blocks(a):
    h, w = a.shape[:2]
    return a.reshape(N, h // N, N, w // N, -1).mean((1, 3))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--game", required=True)
    a = ap.parse_args()
    mb = os.path.join(a.game, "profiles", "mechbay")
    bases = sorted(f[:-4] for f in os.listdir(os.path.join(mb, "bases")) if f.lower().endswith(".png"))
    camos = [i for i in range(1, 17) if os.path.exists(os.path.join(mb, "livery", "camo_%02d.jpg" % i))]
    out = [b"SKM1", struct.pack("<III", len(bases), len(camos), N)]
    for code in bases:
        im = np.asarray(Image.open(os.path.join(mb, "bases", code + ".png")).convert("RGBA").resize((512, 512)), float)
        al = im[..., 3:] / 255.0
        p = blocks(np.concatenate([im[..., :3] * al, al * 255.0], axis=2))
        out.append(code.encode()[:8].ljust(8, b"\0"))
        out.append(np.clip(p + 0.5, 0, 255).astype(np.uint8).tobytes())
    for i in camos:
        c = np.asarray(Image.open(os.path.join(mb, "livery", "camo_%02d.jpg" % i)).convert("RGB").resize((512, 512)), float)
        out.append(struct.pack("<I", i))
        out.append(np.clip(blocks(c) + 0.5, 0, 255).astype(np.uint8).tobytes())
    path = os.path.join(mb, "skinmatch.bin")
    with open(path + ".tmp", "wb") as f:
        f.write(b"".join(out))
    os.replace(path + ".tmp", path)
    print("%s: %d skins, %d camos" % (path, len(bases), len(camos)))


if __name__ == "__main__":
    main()
