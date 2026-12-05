"""mlrcap_read.py - read a capture made by the shim's "mlrcap" (tools/mechcap.py).

    python mlrcap_read.py CAPTURE.txt          a summary: shapes by view, near the camera first

As a module: read(path) -> list of shapes {shape, clipper, m (12, rows), cam (12), prims: [{vt, tex,
handle, v: [(x,y,z)], t: [(u,v)] or [], i: [..]}]}.
"""
import math
import sys


def read(path):
    shapes, cur, prim = [], None, None
    for line in open(path, encoding='latin-1'):
        p = line.split()
        if not p:
            continue
        k = p[0]
        if k == 'shape':
            cur = {'shape': p[1], 'clipper': p[3], 'prims': []}
            shapes.append(cur)
        elif k == 'm' and cur is not None:
            cur['m'] = [float(x) for x in p[1:13]]
        elif k == 'cam' and cur is not None:
            cur['cam'] = [float(x) for x in p[1:13]]
        elif k == 'prim' and cur is not None:
            d = dict(zip(p[1::2], p[2::2]))
            prim = {'vt': d.get('vt'), 'tex': d.get('tex'), 'handle': d.get('handle'), 'v': [], 't': [], 'i': []}
            cur['prims'].append(prim)
        elif k == 'v' and prim is not None:
            prim['v'].append(tuple(float(x) for x in p[1:4]))
        elif k == 't' and prim is not None:
            prim['t'].append(tuple(float(x) for x in p[1:3]))
        elif k == 'i' and prim is not None:
            prim['i'] = [int(x) for x in p[1:]]
    return shapes


def main():
    shapes = read(sys.argv[1])
    views = {}
    for s in shapes:
        views.setdefault(s['clipper'], []).append(s)
    for c, ss in views.items():
        cam = ss[0].get('cam') or [0] * 12
        cx, cy, cz = cam[3], cam[7], cam[11]
        print('view %s: %d shapes, camera at %.1f %.1f %.1f' % (c, len(ss), cx, cy, cz))
        rows = []
        for s in ss:
            m = s['m']
            d = math.sqrt((m[3] - cx) ** 2 + (m[7] - cy) ** 2 + (m[11] - cz) ** 2)
            nv = sum(len(p['v']) for p in s['prims'])
            texs = sorted({p['tex'] for p in s['prims']})
            vts = sorted({p['vt'] for p in s['prims']})
            rows.append((d, s['shape'], len(s['prims']), nv, ','.join(vts), ' '.join(texs)[:90], m[3], m[7], m[11]))
        for r in sorted(rows)[:25]:
            print('  %7.1f m  shape %s prims %3d verts %5d  vt %s  at %.1f %.1f %.1f  tex %s' % (r[0], r[1], r[2], r[3], r[4], r[6], r[7], r[8], r[5]))


if __name__ == '__main__':
    main()
