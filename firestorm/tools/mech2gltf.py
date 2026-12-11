#!/usr/bin/env python3
"""mech2gltf: a 'Mech's model (glTF binary, .glb) from tools/mechcap.py's captures.

Of the captures (mlrcap\\<tag>-NN.txt) it takes the one with the bot nearest the camera: the shapes
within --radius metres of the nearest object's shape (terrain patches and the sky dome left out), each
moved to the world by its matrix, the lot set on the origin (its lowest point at y = 0, centred in x
and z), x turned round (the game's left-handed world, glTF's right-handed), each texture once - the
HD picture standing in for it where d3d11\\textures has one, else the game's (mlrcap\\tex).

usage: mech2gltf.py --game C:\\path\\to\\MW4 --tag Mad_Cat-c1-u1 --out madcat.glb [--radius 9] [--max-tex 1024]
"""
import argparse
import glob
import io
import json
import math
import os
import struct
import sys

from PIL import Image

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from mlrcap_read import read  # noqa: E402

TERRAIN = '006F7544'


def objects(shapes):
    cam = shapes[0]['cam']
    c = (cam[3], cam[7], cam[11])
    out = []
    seen = set()
    for s in shapes:
        if s['shape'] in seen or not s['prims'] or any(p['vt'] == TERRAIN for p in s['prims']):
            continue
        seen.add(s['shape'])
        m = s['m']
        d = math.dist((m[3], m[7], m[11]), c)
        if d < 1:                                   # the sky dome, the cockpit
            continue
        out.append((d, s))
    return sorted(out, key=lambda x: x[0])


def mechlike(ob, s, radius=9.0, parts=8):
    """Whether the object s is a 'Mech's: many shapes about it (a prop, a crate, is one or two)."""
    c = (s['m'][3], s['m'][7], s['m'][11])
    return sum(1 for d, t in ob if math.dist((t['m'][3], t['m'][7], t['m'][11]), c) < radius) >= parts


def pick(game, tag):
    """(distance, capture file, objects - the bot's first) of the capture with the bot nearest."""
    best = None
    for f in sorted(glob.glob(os.path.join(game, 'mlrcap', tag + '-[0-9]*.txt'))):
        ob = objects(read(f))
        k = next((i for i, (d, s) in enumerate(ob) if mechlike(ob, s)), None)
        if k is None:
            continue
        ob = ob[k:] + ob[:k]
        if best is None or ob[0][0] < best[0]:
            best = (ob[0][0], f, ob)
    return best


def texture(game, name, max_tex):
    hd = [p for p in glob.glob(os.path.join(game, 'd3d11', 'textures', name + '.*')) if not p.endswith('.txt')]
    src = hd[0] if hd else os.path.join(game, 'mlrcap', 'tex', name + '.png')
    im = Image.open(src)
    alpha = im.mode in ('RGBA', 'LA') or 'transparency' in im.info
    im = im.convert('RGBA' if alpha else 'RGB')
    if max(im.size) > max_tex:
        k = max_tex / max(im.size)
        im = im.resize((int(im.size[0] * k), int(im.size[1] * k)), Image.LANCZOS)
    b = io.BytesIO()
    if alpha:
        im.save(b, 'PNG', optimize=True)
        return b.getvalue(), 'image/png', bool(hd), True
    im.save(b, 'JPEG', quality=90)
    return b.getvalue(), 'image/jpeg', bool(hd), False


def base_skin(game, name):
    """The 'Mech skin (mechbay_livery.py's bases\\) a captured, painted skin was painted from, or None: the
    one whose own picture matches the capture where the skin shows through (its alpha near 1)."""
    bases = os.path.join(game, 'profiles', 'mechbay', 'bases')
    cap = os.path.join(game, 'mlrcap', 'tex', name + '.png')
    if not os.path.isdir(bases) or not os.path.exists(cap):
        return None
    import numpy as np
    c = np.asarray(Image.open(cap).convert('RGB').resize((64, 64), Image.BOX), np.float32)
    best = None
    for f in glob.glob(os.path.join(bases, '*.png')):
        im = Image.open(f)
        if im.mode != 'RGBA':
            continue
        b = np.asarray(im.resize((64, 64), Image.BOX), np.float32)
        m = b[..., 3] > 230
        if m.sum() < 20:                            # (some skins show through little: the Avatar, 1%)
            continue
        e = float(np.mean((b[..., :3][m] - c[m]) ** 2))
        if best is None or e < best[0]:
            best = (e, f)
    return best[1] if best and best[0] < 150 else None


def main():
    ap = argparse.ArgumentParser(description=__doc__.split('\n')[0])
    ap.add_argument('--game', required=True)
    ap.add_argument('--tag', required=True)
    ap.add_argument('--out', required=True)
    ap.add_argument('--radius', type=float, default=9.0)
    ap.add_argument('--max-tex', type=int, default=1024)
    ap.add_argument('--no-untwist', action='store_true')
    ap.add_argument('--face', type=float, default=0, help='a further turn, degrees, for a model facing wrong')
    a = ap.parse_args()
    best = pick(a.game, a.tag)
    if not best:
        sys.exit('no captures of %s' % a.tag)
    d0, f, ob = best
    # The bot's parts: those within --radius of its torso. (Of the nearest shape, a foot as often as not,
    # cut a big 'Mech's far arm off: the Behemoth's both, 3.4 - 5.4 m from its torso.)
    root = ob[0][1]['m']
    rx, ry, rz = root[3], root[7], root[11]
    parts = [s for d, s in ob if math.dist((s['m'][3], s['m'][7], s['m'][11]), (rx, ry, rz)) < a.radius]
    body = max(parts, key=lambda s: sum(len(p['v']) for p in s['prims']))['m']
    parts = [s for d, s in ob if math.dist((s['m'][3], s['m'][7], s['m'][11]), (body[3], body[7], body[11])) < a.radius]
    print('%s: the bot %.1f m away, %d shapes' % (os.path.basename(f), d0, len(parts)))
    # The bot's torso is turned on its legs (torso twist; it aims at the player): turned back, over the
    # legs, about the torso's upright axis. The torso's front is its matrix's z column (it faces the
    # camera); the legs' parts have frames of their own, so their front is found from the legs
    # themselves: square to the line between the two legs, on the torso's side.
    def heading(m):
        return math.atan2(m[2], m[10])

    def near(a, b, tol=math.radians(3)):
        return abs((a - b + math.pi) % (2 * math.pi) - math.pi) < tol

    def world(m, v):
        x, y, z = v
        return (m[0] * x + m[1] * y + m[2] * z + m[3], m[4] * x + m[5] * y + m[6] * z + m[7],
                m[8] * x + m[9] * y + m[10] * z + m[11])
    torso = max(parts, key=lambda s: sum(len(p['v']) for p in s['prims']))
    th, ty = heading(torso['m']), torso['m'][7]
    # Left and right: a 'Mech is made of mirrored pairs of parts (the same mesh, the same height, apart
    # sideways); the line between a pair's centres is the 'Mech's side-to-side, square to its front.
    def centre(s):
        w = [world(s['m'], v) for p in s['prims'] for v in p['v']]
        return (sum(q[0] for q in w) / len(w), sum(q[1] for q in w) / len(w), sum(q[2] for q in w) / len(w)) if w else None

    def lateral(group):
        # the group's side-to-side heading (radians, mod pi) from its mirrored pairs, or None
        sx = sy = 0.0
        info = [(s, sum(len(p['v']) for p in s['prims']), centre(s)) for s in group]
        info = [q for q in info if q[2]]
        used = set()
        for i, (s1, n1, c1) in enumerate(info):
            for j in range(i + 1, len(info)):
                s2, n2, c2 = info[j]
                if i in used or j in used or n1 != n2 or abs(c1[1] - c2[1]) > 0.3:
                    continue
                d = math.hypot(c2[0] - c1[0], c2[2] - c1[2])
                if d < 0.8:
                    continue
                g = 2 * math.atan2(c2[0] - c1[0], c2[2] - c1[2])      # (doubled: a heading mod pi)
                sx += math.sin(g) * n1 * d
                sy += math.cos(g) * n1 * d
                used |= {i, j}
                break
        return math.atan2(sx, sy) / 2 if sx or sy else None

    def square(lat, toward):
        # of the two headings square to lat, the one nearer toward
        f1, f2 = lat + math.pi / 2, lat - math.pi / 2
        d1 = abs((f1 - toward + math.pi) % (2 * math.pi) - math.pi)
        d2 = abs((f2 - toward + math.pi) % (2 * math.pi) - math.pi)
        return f1 if d1 < d2 else f2
    # (a part made facing backwards turns with the torso too: the Cauldron-Born's shoulder cannon)
    upper = [s for s in parts if (near(heading(s['m']), th) or near(heading(s['m']), th + math.pi))
             and s['m'][7] > ty - 3.0]
    lower = [s for s in parts if s not in upper]
    lu, ll = lateral(upper), lateral(lower)
    tf = square(lu, th) if lu is not None else th      # the torso's front: on its z column's side
    lf = square(ll, tf) if ll is not None else tf      # the legs': on the torso's
    print('axes: torso %s legs %s' % (lu is not None, ll is not None))
    th = tf
    twist = (lf - th + math.pi) % (2 * math.pi) - math.pi
    if abs(twist) < math.radians(4) or a.no_untwist:
        twist = 0
    lh = lf
    print('torso twist %.0f deg' % math.degrees(twist))
    px, pz = torso['m'][3], torso['m'][11]
    tc, ts = math.cos(twist), math.sin(twist)
    # every primitive in world space, grouped by texture
    groups = {}
    for s in parts:
        m = s['m']
        turned = twist and s in upper
        for p in s['prims']:
            if not p['v'] or not p['i'] or not p['t'] or p['tex'] in ('-', None):
                continue
            g = groups.setdefault(p['tex'], {'pos': [], 'uv': [], 'idx': []})
            base = len(g['pos'])
            for x, y, z in p['v']:
                wx, wy, wz = (m[0] * x + m[1] * y + m[2] * z + m[3], m[4] * x + m[5] * y + m[6] * z + m[7],
                              m[8] * x + m[9] * y + m[10] * z + m[11])
                if turned:                          # (a turn by +twist about y: heading th -> lh)
                    dx, dz = wx - px, wz - pz
                    wx, wz = px + dx * tc + dz * ts, pz - dx * ts + dz * tc
                g['pos'].append((wx, wy, wz))
            g['uv'] += p['t']
            ii = p['i']
            for k in range(0, len(ii) - 2, 3):
                g['idx'] += [base + ii[k], base + ii[k + 2], base + ii[k + 1]]   # (x turned round: the winding too)
    # facing the viewer (+z, glTF's): the legs' heading
    ang = lh + math.radians(a.face)                # a heading h ends at h - ang: the front to +z, towards a viewer
    ca, sa = math.cos(ang), math.sin(ang)
    for g in groups.values():
        g['pos'] = [(x * ca - z * sa, y, x * sa + z * ca) for x, y, z in g['pos']]
    allp = [q for g in groups.values() for q in g['pos']]
    lo = [min(q[i] for q in allp) for i in range(3)]
    hi = [max(q[i] for q in allp) for i in range(3)]
    cx, cz = (lo[0] + hi[0]) / 2, (lo[2] + hi[2]) / 2
    print('size %.1f x %.1f x %.1f m, %d textures, %d triangles' % (hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2], len(groups),
          sum(len(g['idx']) for g in groups.values()) // 3))
    # glTF binary
    bin_ = bytearray()
    views, accs, meshes_prims, images, textures, materials = [], [], [], [], [], []

    def view(data, target=None):
        while len(bin_) % 4:
            bin_.append(0)
        v = {'buffer': 0, 'byteOffset': len(bin_), 'byteLength': len(data)}
        if target:
            v['target'] = target
        bin_.extend(data)
        views.append(v)
        return len(views) - 1

    for name, g in groups.items():
        pos = [(-(x - cx), y - lo[1], z - cz) for x, y, z in g['pos']]
        pb = struct.pack('<%df' % (len(pos) * 3), *[c for q in pos for c in q])
        ub = struct.pack('<%df' % (len(g['uv']) * 2), *[c for q in g['uv'] for c in q])
        ib = struct.pack('<%dI' % len(g['idx']), *g['idx'])
        accs.append({'bufferView': view(pb, 34962), 'componentType': 5126, 'count': len(pos), 'type': 'VEC3',
                     'min': [min(q[i] for q in pos) for i in range(3)], 'max': [max(q[i] for q in pos) for i in range(3)]})
        ap_ = len(accs) - 1
        accs.append({'bufferView': view(ub, 34962), 'componentType': 5126, 'count': len(g['uv']), 'type': 'VEC2'})
        au = len(accs) - 1
        accs.append({'bufferView': view(ib, 34963), 'componentType': 5125, 'count': len(g['idx']), 'type': 'SCALAR'})
        ai = len(accs) - 1
        base = None if name.endswith(('_64x64', '_32x32')) else base_skin(a.game, name)
        if base:                                    # the skin unpainted, its camo mask in alpha: the bay paints it
            hd = os.path.join(os.path.dirname(os.path.dirname(base)), 'bases_hd', os.path.basename(base))
            b = io.BytesIO()                        # (mechbay_hd.py's, 1024 x 1024, where made)
            Image.open(hd if os.path.exists(hd) else base).convert('RGBA').save(b, 'PNG', optimize=True)
            data, mime, hd, alpha = b.getvalue(), 'image/png', False, False
            print('skin %s: %s' % (name, os.path.basename(base)))
        else:
            data, mime, hd, alpha = texture(a.game, name, a.max_tex)
        images.append({'bufferView': view(data), 'mimeType': mime, 'name': name + (' (HD)' if hd else '')})
        textures.append({'source': len(images) - 1, 'sampler': 0})
        mat = {'name': name, 'pbrMetallicRoughness': {'baseColorTexture': {'index': len(textures) - 1},
               'metallicFactor': 0.3, 'roughnessFactor': 0.7}, 'doubleSided': True}
        if base:
            mat['extras'] = {'role': 'skin'}
        if alpha:
            mat['alphaMode'] = 'MASK'
            mat['alphaCutoff'] = 0.5
            if name.endswith('_64x64') or name.endswith('_32x32'):
                mat['extras'] = {'role': 'decal'}           # the unit's emblem: the Mech Bay puts the pilot's in
        materials.append(mat)
        meshes_prims.append({'attributes': {'POSITION': ap_, 'TEXCOORD_0': au}, 'indices': ai,
                             'material': len(materials) - 1})
    gltf = {'asset': {'version': '2.0', 'generator': 'firestorm mech2gltf'}, 'scene': 0,
            'scenes': [{'nodes': [0]}], 'nodes': [{'mesh': 0, 'name': a.tag}],
            'meshes': [{'primitives': meshes_prims}], 'accessors': accs, 'bufferViews': views,
            'buffers': [{'byteLength': len(bin_)}], 'images': images, 'textures': textures,
            'samplers': [{'magFilter': 9729, 'minFilter': 9987, 'wrapS': 10497, 'wrapT': 10497}],
            'materials': materials}
    js = json.dumps(gltf, separators=(',', ':')).encode()
    js += b' ' * ((4 - len(js) % 4) % 4)
    while len(bin_) % 4:
        bin_.append(0)
    with open(a.out, 'wb') as o:
        o.write(struct.pack('<III', 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(bin_)))
        o.write(struct.pack('<II', len(js), 0x4E4F534A) + js)
        o.write(struct.pack('<II', len(bin_), 0x004E4942) + bytes(bin_))
    print('%s: %d KB' % (a.out, os.path.getsize(a.out) // 1024))


if __name__ == '__main__':
    main()
