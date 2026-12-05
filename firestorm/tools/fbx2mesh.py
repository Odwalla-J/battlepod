"""fbx2mesh.py - binary FBX models into a plain mesh file for the shim's renderer.

  python fbx2mesh.py IN.fbx [OUT.mesh]    without OUT: what the model holds (meshes, triangles, size, units)

Reads the binary FBX format (7.x) directly: the Geometry objects' Vertices, PolygonVertexIndex,
normals and UVs (by polygon vertex or by vertex, direct or indexed) and the per-polygon material;
each Model's Lcl transform and the file's unit (UnitScaleFactor, cm per unit) are applied, so the
mesh comes out in metres, y up, its base at y = 0.

OUT.mesh (little-endian):  "M4MS" u32 version 1, u32 vertices, u32 indices, u32 materials,
  materials x (64-byte name, 64-byte texture file), vertices x (pos 3f, normal 3f, uv 2f, u32 material),
  indices x u32 (triangles).
"""
import math
import os
import struct
import sys
import zlib


def read_fbx(path):
    data = open(path, 'rb').read()
    if not data.startswith(b'Kaydara FBX Binary'):
        raise ValueError('not a binary FBX')
    version = struct.unpack_from('<I', data, 23)[0]
    wide = version >= 7500
    pos = 27

    def prop(p):
        t = chr(data[p]); p += 1
        if t == 'Y': return struct.unpack_from('<h', data, p)[0], p + 2
        if t == 'C': return data[p] != 0, p + 1
        if t == 'I': return struct.unpack_from('<i', data, p)[0], p + 4
        if t == 'F': return struct.unpack_from('<f', data, p)[0], p + 4
        if t == 'D': return struct.unpack_from('<d', data, p)[0], p + 8
        if t == 'L': return struct.unpack_from('<q', data, p)[0], p + 8
        if t in 'SR':
            n = struct.unpack_from('<I', data, p)[0]; p += 4
            v = data[p:p + n]
            return (v.decode('utf-8', 'replace') if t == 'S' else v), p + n
        if t in 'fdlib':
            n, enc, clen = struct.unpack_from('<III', data, p); p += 12
            raw = data[p:p + clen]; p += clen
            if enc == 1: raw = zlib.decompress(raw)
            fmt = {'f': 'f', 'd': 'd', 'l': 'q', 'i': 'i', 'b': 'B'}[t]
            return list(struct.unpack('<%d%s' % (n, fmt), raw[:n * struct.calcsize(fmt)])), p
        raise ValueError('property type %r at %d' % (t, p - 1))

    def node(p):
        if wide:
            end, nprop, plen = struct.unpack_from('<QQQ', data, p); p += 24
        else:
            end, nprop, plen = struct.unpack_from('<III', data, p); p += 12
        nlen = data[p]; p += 1
        if end == 0:
            return None, p
        name = data[p:p + nlen].decode('ascii', 'replace'); p += nlen
        props = []
        for _ in range(nprop):
            v, p = prop(p); props.append(v)
        kids = []
        null = 25 if wide else 13
        while p < end - null or (p < end and any(data[p:end])):
            k, p = node(p)
            if k is None: break
            kids.append(k)
        return {'name': name, 'props': props, 'kids': kids}, end

    top = []
    while pos < len(data) - 13:
        n, pos = node(pos)
        if n is None: break
        top.append(n)
    return top


def kid(n, name):
    for k in n['kids']:
        if k['name'] == name: return k
    return None


def kids(n, name):
    return [k for k in n['kids'] if k['name'] == name]


def p70(n):
    out = {}
    P = kid(n, 'Properties70')
    for k in (P['kids'] if P else []):
        if k['name'] == 'P' and len(k['props']) >= 4:
            out[k['props'][0]] = k['props'][4:]
    return out


def euler(rx, ry, rz):            # FBX's default order XYZ: R = Rz * Ry * Rx (degrees)
    a, b, c = (math.radians(v) for v in (rx, ry, rz))
    cx, sx, cy, sy, cz, sz = math.cos(a), math.sin(a), math.cos(b), math.sin(b), math.cos(c), math.sin(c)
    Rx = [[1, 0, 0], [0, cx, -sx], [0, sx, cx]]
    Ry = [[cy, 0, sy], [0, 1, 0], [-sy, 0, cy]]
    Rz = [[cz, -sz, 0], [sz, cz, 0], [0, 0, 1]]
    mm = lambda A, B: [[sum(A[i][k] * B[k][j] for k in range(3)) for j in range(3)] for i in range(3)]
    return mm(Rz, mm(Ry, Rx))


def layer(geo, lname, dname, iname, npv, cpi, nverts):
    """Per polygon-vertex values of a layer element (normals, UVs)."""
    L = kid(geo, lname)
    if not L: return None
    vals = kid(L, dname)['props'][0]
    width = 3 if lname == 'LayerElementNormal' else 2
    mapping = kid(L, 'MappingInformationType')['props'][0]
    ref = kid(L, 'ReferenceInformationType')['props'][0]
    idx = kid(L, iname)['props'][0] if kid(L, iname) else None
    out = []
    for k in range(npv):
        j = k if mapping == 'ByPolygonVertex' else cpi[k]
        if ref in ('IndexToDirect', 'Index') and idx is not None: j = idx[j]
        out.append(tuple(vals[j * width:(j + 1) * width]))
    return out


def load(path):
    top = read_fbx(path)
    G = next(n for n in top if n['name'] == 'GlobalSettings')
    gs = p70(G)
    unit = gs.get('UnitScaleFactor', [1.0])[0] / 100.0          # metres per unit
    up = gs.get('UpAxis', [1])[0]
    objs = next(n for n in top if n['name'] == 'Objects')
    conns = next(n for n in top if n['name'] == 'Connections')
    links = [(c['props'][1], c['props'][2]) for c in conns['kids'] if c['name'] == 'C']
    byid = {}
    for o in objs['kids']:
        if o['props']: byid[o['props'][0]] = o
    mats = {}
    for o in objs['kids']:
        if o['name'] == 'Material':
            mats[o['props'][0]] = o['props'][1].split('\x00')[0]
    verts, tris, matnames = [], [], []
    for geo in (o for o in objs['kids'] if o['name'] == 'Geometry' and kid(o, 'Vertices')):
        gid = geo['props'][0]
        model = next((byid[b] for a, b in links if a == gid and b in byid and byid[b]['name'] == 'Model'), None)
        M = [[1, 0, 0], [0, 1, 0], [0, 0, 1]]; T = [0, 0, 0]
        mlist = []
        if model:
            mp = p70(model)
            S = mp.get('Lcl Scaling', [1, 1, 1]); Rr = mp.get('Lcl Rotation', [0, 0, 0]); T = list(mp.get('Lcl Translation', [0, 0, 0]))
            R = euler(*Rr)
            M = [[R[i][j] * S[j] for j in range(3)] for i in range(3)]
            mlist = [mats[a] for a, b in links if b == model['props'][0] and a in mats]
        base = []
        for name in mlist or ['default']:
            if name not in matnames: matnames.append(name)
            base.append(matnames.index(name))
        P = kid(geo, 'Vertices')['props'][0]
        pvi = kid(geo, 'PolygonVertexIndex')['props'][0]
        cpi = [i if i >= 0 else ~i for i in pvi]
        npv = len(pvi)
        N = layer(geo, 'LayerElementNormal', 'Normals', 'NormalsIndex', npv, cpi, len(P) // 3)
        UV = layer(geo, 'LayerElementUV', 'UV', 'UVIndex', npv, cpi, len(P) // 3)
        LM = kid(geo, 'LayerElementMaterial')
        pmat = kid(LM, 'Materials')['props'][0] if LM and kid(LM, 'Materials') else None
        allsame = LM and kid(LM, 'MappingInformationType')['props'][0] == 'AllSame'
        poly, pi = [], 0
        for k in range(npv):
            poly.append(k)
            if pvi[k] < 0:
                m = base[0]
                if pmat:
                    mi = pmat[0] if allsame else pmat[pi]
                    m = base[mi] if mi < len(base) else base[0]
                first = len(verts)
                for q in poly:
                    i = cpi[q]
                    x, y, z = P[i * 3:i * 3 + 3]
                    p = [sum(M[r][c] * v for c, v in enumerate((x, y, z))) + T[r] for r in range(3)]
                    n = N[q] if N else (0, 1, 0)
                    n = [sum(M[r][c] * v for c, v in enumerate(n)) for r in range(3)]
                    uv = UV[q] if UV else (0, 0)
                    verts.append([p, n, (uv[0], 1 - uv[1]), m])
                for t in range(1, len(poly) - 1):
                    tris.append((first, first + t, first + t + 1))
                poly = []; pi += 1
    for v in verts:                           # metres; y up
        p, n = v[0], v[1]
        if up == 2: p = [p[0], p[2], -p[1]]; n = [n[0], n[2], -n[1]]
        v[0] = [c * unit for c in p]
        l = math.sqrt(sum(c * c for c in n)) or 1
        v[1] = [c / l for c in n]
    ymin = min(v[0][1] for v in verts)
    for v in verts: v[0][1] -= ymin
    return verts, tris, matnames


def material_textures(fbx, names):
    """The texture of each material, from the .material file beside the FBX ([name] albedo = file)."""
    path = os.path.splitext(fbx)[0] + '.material'
    out, cur = {}, None
    if os.path.exists(path):
        for l in open(path, encoding='utf-8', errors='replace'):
            l = l.strip()
            if l.startswith('[') and l.endswith(']'): cur = l[1:-1]
            elif cur and '=' in l:
                k, v = (s.strip() for s in l.split('=', 1))
                if k == 'albedo': out[cur] = v
    first = next(iter(out.values()), '')
    return [out.get(n, first) for n in names]


def main():
    if len(sys.argv) < 2:
        print(__doc__); return 1
    verts, tris, mats = load(sys.argv[1])
    tex = material_textures(sys.argv[1], mats)
    lo = [min(v[0][i] for v in verts) for i in range(3)]
    hi = [max(v[0][i] for v in verts) for i in range(3)]
    print('%s: %d vertices, %d triangles, size %.2f x %.2f x %.2f m, materials %s' % (
        os.path.basename(sys.argv[1]), len(verts), len(tris), hi[0] - lo[0], hi[1] - lo[1], hi[2] - lo[2],
        ', '.join('%s=%s' % (m, t) for m, t in zip(mats, tex))))
    if len(sys.argv) > 2:
        with open(sys.argv[2], 'wb') as f:
            f.write(b'M4MS' + struct.pack('<IIII', 1, len(verts), len(tris) * 3, len(mats)))
            for m, t in zip(mats, tex):
                f.write(m.encode()[:63].ljust(64, b'\0') + t.encode()[:63].ljust(64, b'\0'))
            for p, n, uv, m in verts:
                f.write(struct.pack('<8fI', *p, *n, *uv, m))
            for t in tris:
                f.write(struct.pack('<3I', *t))
    return 0


if __name__ == '__main__':
    sys.exit(main())
