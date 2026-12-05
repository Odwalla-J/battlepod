"""glbview.py - a quick look at a .glb from mech2gltf.py: front, side, back and three-quarter views,
software-rendered (textured, z-buffered, flat lit) into one PNG.

    python glbview.py MODEL.glb OUT.png [size]
"""
import io
import json
import math
import struct
import sys

import numpy as np
from PIL import Image


def load(path, camo=None):
    """camo - a camo picture (numpy, 0-1 RGB) to paint the skins with (mech2gltf's role 'skin')."""
    d = open(path, 'rb').read()
    jl = struct.unpack_from('<I', d, 12)[0]
    js = json.loads(d[20:20 + jl])
    b0 = 20 + jl + 8
    binb = d[b0:]

    def acc(i):
        a = js['accessors'][i]
        v = js['bufferViews'][a['bufferView']]
        n = {'SCALAR': 1, 'VEC2': 2, 'VEC3': 3}[a['type']]
        dt = {5126: np.float32, 5125: np.uint32}[a['componentType']]
        return np.frombuffer(binb, dt, a['count'] * n, v.get('byteOffset', 0)).reshape(-1, n) if n > 1 else \
            np.frombuffer(binb, dt, a['count'], v.get('byteOffset', 0))
    out = []
    for p in js['meshes'][0]['primitives']:
        img = js['images'][js['textures'][js['materials'][p['material']]['pbrMetallicRoughness']['baseColorTexture']['index']]['source']]
        v = js['bufferViews'][img['bufferView']]
        tex = np.asarray(Image.open(io.BytesIO(binb[v['byteOffset']:v['byteOffset'] + v['byteLength']])).convert('RGBA'), dtype=np.float32) / 255
        mat = js['materials'][p['material']]
        if camo is not None and mat.get('extras', {}).get('role') == 'skin':
            c = np.asarray(Image.fromarray((camo * 255).astype(np.uint8)).resize(tex.shape[1::-1]), np.float32) / 255
            a = tex[..., 3:4]
            tex = np.concatenate([a * tex[..., :3] + (1 - a) * c, np.ones_like(a)], -1)
        out.append((acc(p['attributes']['POSITION']), acc(p['attributes']['TEXCOORD_0']), acc(p['indices']).reshape(-1, 3), tex))
    return out


def render(prims, yaw, size):
    img = np.full((size, size, 3), 0.12, np.float32)
    zb = np.full((size, size), 1e9, np.float32)
    allp = np.concatenate([p[0] for p in prims])
    lo, hi = allp.min(0), allp.max(0)
    sc = size * 0.9 / max(hi[1] - lo[1], hi[0] - lo[0], hi[2] - lo[2])
    c, s = math.cos(yaw), math.sin(yaw)
    L = np.array([0.4, 0.7, 0.6]); L /= np.linalg.norm(L)
    for P, T, I, tex in prims:
        x = P[:, 0] * c + P[:, 2] * s         # (seen from +z: x to the right)
        z = -(-P[:, 0] * s + P[:, 2] * c)      # the viewer at +z, as three.js's camera
        y = P[:, 1]
        sx = size / 2 + x * sc
        sy = size * 0.95 - (y - lo[1]) * sc
        th, tw = tex.shape[:2]
        for a, b, d in I:
            ax, ay, bx, by, dx, dy = sx[a], sy[a], sx[b], sy[b], sx[d], sy[d]
            minx, maxx = int(max(min(ax, bx, dx), 0)), int(min(max(ax, bx, dx), size - 1))
            miny, maxy = int(max(min(ay, by, dy), 0)), int(min(max(ay, by, dy), size - 1))
            if minx > maxx or miny > maxy:
                continue
            den = (by - dy) * (ax - dx) + (dx - bx) * (ay - dy)
            if abs(den) < 1e-9:
                continue
            n = np.cross(np.array([x[b] - x[a], y[b] - y[a], z[b] - z[a]]), np.array([x[d] - x[a], y[d] - y[a], z[d] - z[a]]))
            nl = np.linalg.norm(n)
            shade = 0.45 + 0.55 * abs(np.dot(n / nl, L)) if nl > 0 else 0.7
            gx, gy = np.meshgrid(np.arange(minx, maxx + 1) + 0.5, np.arange(miny, maxy + 1) + 0.5)
            w0 = ((by - dy) * (gx - dx) + (dx - bx) * (gy - dy)) / den
            w1 = ((dy - ay) * (gx - dx) + (ax - dx) * (gy - dy)) / den
            w2 = 1 - w0 - w1
            inside = (w0 >= 0) & (w1 >= 0) & (w2 >= 0)
            if not inside.any():
                continue
            zz = w0 * z[a] + w1 * z[b] + w2 * z[d]
            u = w0 * T[a, 0] + w1 * T[b, 0] + w2 * T[d, 0]
            v = w0 * T[a, 1] + w1 * T[b, 1] + w2 * T[d, 1]
            tx = (np.mod(u, 1) * (tw - 1)).astype(int)
            ty = (np.mod(v, 1) * (th - 1)).astype(int)
            col = tex[ty, tx]
            sub = zb[miny:maxy + 1, minx:maxx + 1]
            m = inside & (zz < sub) & (col[..., 3] > 0.5)
            sub[m] = zz[m]
            img[miny:maxy + 1, minx:maxx + 1][m] = col[..., :3][m] * shade
    return (np.clip(img, 0, 1) * 255).astype(np.uint8)


def main():
    prims = load(sys.argv[1])
    size = int(sys.argv[3]) if len(sys.argv) > 3 else 320
    views = [render(prims, a, size) for a in (0, math.pi / 2, math.pi, math.pi * 0.25)]
    Image.fromarray(np.concatenate(views, 1)).save(sys.argv[2])


if __name__ == '__main__':
    main()
