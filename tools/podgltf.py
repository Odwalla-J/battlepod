#!/usr/bin/env python3
"""The pods' own 3D models as glTF, for the Mech Bay and the console.

BattleTech 3.0's 'Mechs and Red Planet's racers come out of the cockpit's TI
archive (`battletech_ti_res`, `red_planet_ti_res`), drawn the way the pod drew
them: model.py's interpreter, but run the way the renderer runs a model -
one path, the one its predicates choose for a thing's variables (src/mesh.h's
mesh_eval, ported) - so a model's levels of detail and damaged states are not
stacked in one picture, and its paint is the paint it was asked for.

  * A BattleTech 3.0 'Mech is parts hung on a skeleton (render.py's Assembly,
    which places them). Its paint scheme is variable 1, paint * 10 + trim
    (teslatech/games/bt3.py): the geometry is the same for all of them, so
    each chassis is one .glb with a material per slot, and beside it a .json
    of each slot's colour for every scheme, for the viewer to paint it with.
  * A Red Planet racer is one model (a few with sub-models). The ROM's racer
    table (22 records of 400 bytes at 0x7ACCC in ROM3_0: the name, then the
    body's model id) says which.

The pod's space is left-handed (x right, y up, z into the screen, the front
of a thing towards +z); glTF's is right-handed, so x is negated. Models stand
on y = 0, centred on x and z, in the pod's units (metres).

Each out dir gets an index.json for the Mech Bay: for every vehicle the game's
setup offers (its option value), the model and its colour table, and which of
the setup's fields make the scheme ("paint * 10 + accent" for BattleTech 3.0,
"color" for Red Planet: its 1-9).

usage:
  podgltf.py bt3 <battletech_ti_res> <ROM3_0> <out dir>
  podgltf.py rp <red_planet_ti_res> <ROM3_0> <out dir>
  podgltf.py --selftest
"""
import json
import math
import os
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import model as M  # noqa: E402

STREAM = M.STREAM
VARMAX = 64
DEPTH = 3

BT3_CHASSIS = {451: "loki", 452: "madcat", 453: "vulture", 454: "thor", 455: "sunder", 456: "avatar"}
BT3_PAINTS, BT3_TRIMS = 6, 8

RP_TABLE, RP_STRIDE, RP_COUNT, ROM_BASE = 0x7ACCC, 0x190, 22, 0x020FFFE4

FIXED = {0x040: 6, 0x060: 1, 0x080: 0, 0x0E0: 4, 0x100: 4, 0x120: 4, 0x180: 3, 0x1C0: 1, 0x1E0: 1,
         0x200: 3, 0x220: 4, 0x280: 3, 0x2A0: 3, 0x2E0: 2, 0x300: 2, 0x340: 2, 0x380: 0, 0x3A0: 0,
         0x3C0: 1, 0x3E0: 2, 0x400: 0, 0x440: 1, 0x500: 0, 0x520: 5, 0x540: 5}


def f32(v):
    return struct.unpack(">f", struct.pack(">I", v & 0xFFFFFFFF))[0]


def words(data):
    n = len(data) // 4
    return list(struct.unpack(">%dI" % n, data[:n * 4]))


def pred_len(op):
    if op == 0x000:
        return 0
    if op in (0x020, 0x040, 0x060, 0x080, 0x0A0):
        return 1
    if 0x0C0 <= op <= 0x2E0 and op % 0x20 == 0:
        return 0
    return -1


def pred_end(w, at):
    """Where a predicate program ends, past its $000."""
    for _ in range(64):
        op = w[at]
        at += 1
        if op == 0x000:
            return at
        n = pred_len(op)
        if n < 0:
            raise M.Desync("predicate opcode $%03X" % op)
        at += n
    raise M.Desync("predicate did not terminate")


def pred_eval(w, at, var, dist):
    """The predicate, run: a postfix program on a small stack."""
    st = []
    for _ in range(64):
        op = w[at]
        at += 1
        if op == 0x000:
            break
        if op in (0x020, 0x040, 0x060, 0x080, 0x0A0):
            v = w[at]
            at += 1
            if op == 0x020:
                x = var[v] if v < len(var) else 0
                st.append(x - (1 << 32) if x & 0x80000000 else x)
            elif op == 0x040:
                st.append(v - (1 << 32) if v & 0x80000000 else v)
            elif op == 0x060:
                st.append(0)
            else:
                st.append(dist)
            continue
        if op == 0x0C0:             # a global the renderer keeps: blinking lights
            st.append(0)
            continue
        if op == 0x2A0:
            if not st:
                return False
            st[-1] = int(not st[-1])
            continue
        if len(st) < 2:
            return False
        b = st.pop()
        a = st.pop()
        st.append(a & b if op == 0x160 else int(a == b) if op == 0x200 else int(a > b) if op == 0x220
                  else int(a < b) if op == 0x260 else 0)
    return bool(st and st[-1])


class Mesh(object):
    def __init__(self):
        self.vert = {}              # slot -> (x, y, z)
        self.poly = []              # ([slots], material)
        self.mat = {}               # index -> (kind, r, g, b)

    def top(self):
        return max(self.vert) + 1 if self.vert else 0

    def mtop(self):
        return max(self.mat) + 1 if self.mat else 0

    def merge(self, part, at=(0.0, 0.0, 0.0)):
        vb, mb = self.top(), self.mtop()
        for k, (x, y, z) in part.vert.items():
            self.vert[vb + k] = (x + at[0], y + at[1], z + at[2])
        for k, v in part.mat.items():
            self.mat[mb + k] = v
        for vs, m in part.poly:
            if all(v in part.vert for v in vs):
                self.poly.append(([vb + v for v in vs], mb + m))


def evaluate(data, var, lib=None, dist=0.0, depth=0, faces=False):
    """Run a model the way the renderer does (src/mesh.h mesh_eval_depth).

    faces: also draw what each face-facing group (`$300`/`$340`) keeps for
    the other way round - a renderer turns the thing and shows both; one path
    shows a racer with parts of it missing. Each such arm is walked after the
    main one, from the state (calls, node frame) it branched in; a walk ends
    where an earlier one already was in that same state."""
    w = words(data)
    n = len(w)
    m = Mesh()
    if n < STREAM:
        return m
    # Nodes: `$040 node parent slot dx dy dz` hangs a node off its parent;
    # `$060 node` draws in that node's frame until `$080`. A racer's wheels
    # and legs are one sub-model drawn at three nodes down each side this way.
    # Here at the rest pose: a node's frame is its offset from the root.
    node = {0: (0.0, 0.0, 0.0)}
    pending = [(STREAM, (), (), (0.0, 0.0, 0.0))]
    been = set()
    guard = 0
    # Sub-models are merged at the end, past the slots this model writes: merged
    # at once, its own vertices and materials overwrote theirs (src/mesh.h).
    parts = []
    while pending:
        at, stack, frames, here = pending.pop(0)
        stack, frames = list(stack), list(frames)
        while at < n and guard < 400000:
            guard += 1
            if faces:
                state = (at, len(stack), here)
                if state in been:
                    break
                been.add(state)
            op = w[at]
            at += 1
            if op == 0x000:
                if not stack and not m.poly and at < n and w[at] == 0x4E0:
                    continue                    # a box model: its material, corners and faces follow
                if not stack:
                    break
                at = stack.pop()
            elif op == 0x020:
                stack.append(at + 1)
                at = w[at] // 32
            elif op == 0x2C0:
                at = w[at] // 32
            elif op in (0x320, 0x360):
                end = pred_end(w, at)
                take = pred_eval(w, at, var, dist)
                if op == 0x360:
                    take = not take
                at = w[end] // 32 if take else end + 1
            elif op == 0x420:
                end = pred_end(w, at)
                if w[end] < VARMAX:
                    var[w[end]] = int(pred_eval(w, at, var, dist))
                at = end + 1
            elif op == 0x2E0:
                at = w[at + 1] // 32         # plane-side jump: the walls of RP's ramps 3, 15 (src/mesh.h)
            elif op in (0x300, 0x340):
                if faces:
                    pending.append((w[at + 1] // 32, tuple(stack), tuple(frames), here))
                at += 2
            elif op == 0x0A0:
                m.vert[w[at]] = (f32(w[at + 1]) + here[0], f32(w[at + 2]) + here[1], f32(w[at + 3]) + here[2])
                at += 4
            elif op == 0x0C0:
                base, cnt = w[at], w[at + 1]
                for k in range(cnt):
                    o = at + 2 + k * 3
                    m.vert[base + k] = (f32(w[o]) + here[0], f32(w[o + 1]) + here[1], f32(w[o + 2]) + here[2])
                at += 2 + cnt * 3
            elif op in (0x240, 0x260):
                nv = w[at + 1]
                if nv < 3 or nv > 64:
                    break
                m.poly.append((w[at + 2:at + 2 + nv], w[at + 2 + nv]))
                at += 3 + nv
            elif op in (0x4C0, 0x4E0):
                m.mat[w[at]] = (0 if op == 0x4C0 else 1, f32(w[at + 1]), f32(w[at + 2]), f32(w[at + 3]))
                at += 5
            elif op in (0x520, 0x540):
                d, s0 = w[at], w[at + 3]
                if s0 in m.mat:
                    m.mat[d] = m.mat[s0]            # seen close up: the near material
                at += 5
            elif op == 0x460:
                rid = w[at + 2]
                if lib and depth + 1 < DEPTH and rid in lib:
                    parts.append((evaluate(lib[rid], var, lib, dist, depth + 1, faces), here))
                at += 3
            elif op == 0x040:
                nd, par = w[at], w[at + 1]
                p0 = node.get(par, (0.0, 0.0, 0.0))
                node[nd] = (p0[0] + f32(w[at + 3]), p0[1] + f32(w[at + 4]), p0[2] + f32(w[at + 5]))
                at += 6
            elif op == 0x060:
                frames.append(here)
                here = node.get(w[at], here)
                at += 1
            elif op == 0x080:
                here = frames.pop() if frames else (0.0, 0.0, 0.0)
            elif op == 0x160:
                at += 2 + 3 * w[at + 1]
            elif op == 0x1A0:
                at += 2 + 2 * w[at + 1]
            elif op in (0x560, 0x580):
                at += 3 + w[at + 2]
            elif op == 0x480:
                at += 4
            elif op == 0x4A0:
                pass
            elif op in FIXED:
                at += FIXED[op]
            else:
                break
    for part, at in parts:
        m.merge(part, at)
    return m


def evaluate_near(data, var):
    """A model seen close up and whole, the way the emulator draws a 'Mech's
    arms (src/mesh.h MESH_NEAR): every face-facing group drawn both ways
    (`$300`/`$340` - the forearm and its gun sit behind them), a test of the
    distance taking the near level of detail, a bare variable test - a
    weapon pod's intact value - taken as intact; any other predicate (the
    paint scheme's) evaluated. Calls carry on past themselves; a position is
    walked once. No sub-models (`$460`)."""
    w = words(data)
    n = len(w)
    m = Mesh()
    if n < STREAM:
        return m
    seen = set()
    work = [STREAM]
    guard = 0
    while work:
        at = work.pop()
        while at < n and guard < 400000:
            guard += 1
            if at in seen:
                break
            seen.add(at)
            op = w[at]
            at += 1
            if op == 0x000:
                break
            if op == 0x020:
                work.append(w[at] // 32)
                at += 1
            elif op == 0x2C0:
                at = w[at] // 32
            elif op in (0x320, 0x360):
                end = pred_end(w, at)
                prog = w[at:end]
                if 0x0A0 in prog or 0x080 in prog[::2]:
                    take = False                                # the near level of detail
                elif end - at == 3 and w[at] == 0x020:
                    take = True                                 # intact
                else:
                    take = pred_eval(w, at, var, 0.0)
                    if op == 0x360:
                        take = not take
                at = w[end] // 32 if take else end + 1
            elif op == 0x420:
                at = pred_end(w, at) + 1
            elif op in (0x300, 0x340):
                work.append(w[at + 1] // 32)                    # both ways
                at += 2
            elif op == 0x0A0:
                m.vert[w[at]] = (f32(w[at + 1]), f32(w[at + 2]), f32(w[at + 3]))
                at += 4
            elif op == 0x0C0:
                base, cnt = w[at], w[at + 1]
                for k in range(cnt):
                    o = at + 2 + k * 3
                    m.vert[base + k] = (f32(w[o]), f32(w[o + 1]), f32(w[o + 2]))
                at += 2 + cnt * 3
            elif op in (0x240, 0x260):
                nv = w[at + 1]
                if nv < 3 or nv > 64:
                    break
                m.poly.append((w[at + 2:at + 2 + nv], w[at + 2 + nv]))
                at += 3 + nv
            elif op in (0x4C0, 0x4E0):
                m.mat[w[at]] = (0 if op == 0x4C0 else 1, f32(w[at + 1]), f32(w[at + 2]), f32(w[at + 3]))
                at += 5
            elif op in (0x520, 0x540):
                if w[at + 3] in m.mat:
                    m.mat[w[at]] = m.mat[w[at + 3]]
                at += 5
            elif op == 0x460:
                at += 3
            elif op == 0x160:
                at += 2 + 3 * w[at + 1]
            elif op == 0x1A0:
                at += 2 + 2 * w[at + 1]
            elif op in (0x560, 0x580):
                at += 3 + w[at + 2]
            elif op == 0x480:
                at += 4
            elif op == 0x4A0:
                pass
            elif op in FIXED:
                at += FIXED[op]
            else:
                break
    return m


def run(data, vars_, lib, faces=False):
    var = [0] * VARMAX
    for k, v in vars_.items():
        var[k] = v
    return evaluate(data, var, lib, faces=faces)


# ------------------------------------------------------------------ glTF

def gltf(mesh, path, names=None):
    """A binary glTF of a Mesh: a primitive per material, flat shaded."""
    vs = mesh.vert
    xs = [v[0] for v in vs.values()] or [0]
    zs = [v[2] for v in vs.values()] or [0]
    ys = [v[1] for v in vs.values()] or [0]
    cx, cz, by = (min(xs) + max(xs)) / 2, (min(zs) + max(zs)) / 2, min(ys)

    def place(v):
        x, y, z = vs[v]
        return (-(x - cx), y - by, z - cz)      # (left-handed to right-handed: x negated)

    polys = settle(mesh)
    groups = {}
    for slots, mat, single, lift in polys:
        groups.setdefault((mat, single), []).append((slots, lift))

    bin_ = bytearray()
    views, accessors, prims, materials = [], [], [], []
    for mat, single in sorted(groups):
        pos, nor = [], []
        for slots, lift in groups[(mat, single)]:
            p = [place(s) for s in slots]
            if lift:
                p = [(q[0] + lift[0], q[1] + lift[1], q[2] + lift[2]) for q in p]
            for k in range(1, len(p) - 1):
                a, c, b = p[0], p[k], p[k + 1]     # (x negated: the winding turns over with it)
                u = [b[i] - a[i] for i in range(3)]
                v = [c[i] - a[i] for i in range(3)]
                nx, ny, nz = u[1] * v[2] - u[2] * v[1], u[2] * v[0] - u[0] * v[2], u[0] * v[1] - u[1] * v[0]
                ln = math.sqrt(nx * nx + ny * ny + nz * nz)
                if ln < 1e-9:
                    continue
                for q in (a, b, c):
                    pos.extend(q)
                    nor.extend((nx / ln, ny / ln, nz / ln))
        if not pos:
            continue
        cnt = len(pos) // 3
        acc = []
        for arr, with_box in ((pos, True), (nor, False)):
            off = len(bin_)
            bin_ += struct.pack("<%df" % len(arr), *arr)
            views.append({"buffer": 0, "byteOffset": off, "byteLength": len(arr) * 4, "target": 34962})
            a = {"bufferView": len(views) - 1, "componentType": 5126, "count": cnt, "type": "VEC3"}
            if with_box:
                a["min"] = [min(arr[i::3]) for i in range(3)]
                a["max"] = [max(arr[i::3]) for i in range(3)]
            accessors.append(a)
            acc.append(len(accessors) - 1)
        kind, r, g, b = mesh.mat[mat]
        col = [max(0.0, min(1.0, c)) for c in (r, g, b)]
        lin = [c ** 2.2 for c in col]               # glTF colours are linear
        mt = {"name": (names or {}).get(mat, "m%d" % mat), "doubleSided": not single,
              "pbrMetallicRoughness": {"baseColorFactor": lin + [1.0], "metallicFactor": 0.15,
                                       "roughnessFactor": 0.75},
              "extras": {"slot": mat}}
        if kind == 0:                               # emissive: lamps, markers
            mt["emissiveFactor"] = lin
        materials.append(mt)
        prims.append({"attributes": {"POSITION": acc[0], "NORMAL": acc[1]}, "material": len(materials) - 1})
    doc = {"asset": {"version": "2.0", "generator": "battlepod podgltf.py"},
           "scene": 0, "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0, "name": os.path.basename(path)}],
           "meshes": [{"primitives": prims}], "materials": materials, "accessors": accessors,
           "bufferViews": views, "buffers": [{"byteLength": len(bin_)}]}
    js = json.dumps(doc, separators=(",", ":")).encode()
    js += b" " * (-len(js) % 4)
    bin_ += b"\0" * (-len(bin_) % 4)
    with open(path, "wb") as fh:
        fh.write(struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(bin_)))
        fh.write(struct.pack("<II", len(js), 0x4E4F534A) + js)
        fh.write(struct.pack("<II", len(bin_), 0x004E4942) + bytes(bin_))
    return sum(len(g) for g in groups.values())


def settle(mesh, lift=0.01):
    """The polygons, in drawing order, ready for a modern renderer: (slots,
    material, single-sided, offset).

    The pod draws a face from both sides unless it is in a face-facing group,
    and where two faces lie in one plane the one drawn later wins (src/raster.h
    gives it a depth tolerance). A z-buffer with two faces in one plane flickers
    instead, so: a sheet's two faces - the same corners, wound both ways, each
    its own colour - become one-sided each; a face drawn again exactly over
    an earlier one replaces it; and a face laid over part of another (a stripe,
    a lamp) is lifted a centimetre off it, away from the model's centre (along
    its normal one way or the other: not every face is wound outwards)."""
    vs = mesh.vert
    allv = list(vs.values()) or [(0.0, 0.0, 0.0)]
    centre = [sum(v[i] for v in allv) / len(allv) for i in range(3)]
    out = []
    for slots, mat in mesh.poly:
        if mat not in mesh.mat or len(slots) < 3 or any(s not in vs for s in slots):
            continue
        p = [vs[s] for s in slots]
        u = [p[1][i] - p[0][i] for i in range(3)]
        w = [p[2][i] - p[0][i] for i in range(3)]
        n = (u[1] * w[2] - u[2] * w[1], u[2] * w[0] - u[0] * w[2], u[0] * w[1] - u[1] * w[0])
        ln = math.sqrt(sum(x * x for x in n))
        if ln < 1e-9:
            continue
        n = tuple(x / ln for x in n)
        d = sum(n[i] * p[0][i] for i in range(3))
        lo = [min(q[i] for q in p) for i in range(3)]
        hi = [max(q[i] for q in p) for i in range(3)]
        mid = [sum(q[i] for q in p) / len(p) for i in range(3)]
        away = 1 if sum(n[i] * (mid[i] - centre[i]) for i in range(3)) >= 0 else -1
        out.append({"slots": list(slots), "mat": mat, "n": n, "d": d, "lo": lo, "hi": hi, "away": away,
                    "key": tuple(sorted(slots)), "single": False, "lift": 0, "gone": False})
    for j, b in enumerate(out):
        for a in out[:j]:
            if a["gone"]:
                continue
            dot = sum(a["n"][i] * b["n"][i] for i in range(3))
            if abs(abs(dot) - 1) > 1e-4 or abs(a["d"] - b["d"] * (1 if dot > 0 else -1)) > 1e-3:
                continue
            if not all(a["lo"][i] < b["hi"][i] - 1e-4 and b["lo"][i] < a["hi"][i] - 1e-4
                       or b["hi"][i] - b["lo"][i] < 1e-4 for i in range(3)):
                continue
            if a["key"] == b["key"]:
                if dot < 0:
                    a["single"] = b["single"] = True        # a sheet's two sides
                else:
                    a["gone"] = True                        # drawn again: the later wins
            elif dot > 0:
                b["lift"] = max(b["lift"], a["lift"] + 1)   # laid over it
    res = []
    for f in out:
        if f["gone"]:
            continue
        off = None
        if f["lift"]:
            k = lift * f["lift"] * f["away"]          # off the surface, outwards (a quarter of the faces wind in)
            off = (-f["n"][0] * k, f["n"][1] * k, f["n"][2] * k)   # (in glTF's space: x negated)
        res.append((f["slots"], f["mat"], f["single"], off))
    return res


def colour(c):
    return "#%02x%02x%02x" % tuple(max(0, min(255, int(round(x * 255)))) for x in c[1:])


# ------------------------------------------------------------------ the games

ARMS = (516, 517)                   # every 'Mech's right and left arm assemblies
HANG = ((1.38, 1.80, -1.50), (-1.38, 1.80, -1.50))     # where they hang off the root (516/517's node)
CHASSIS_NAME = {451: "Loki", 452: "MadCat", 453: "Vulture", 454: "Thor", 455: "Sunder", 456: "Avatar"}


def sides(lib, parts):
    """render.py's Assembly picks which of a mirrored pair hangs on a side by
    which touches its parent - and on the Loki, Thor and Sunder it hangs the
    calves (472/475) on the wrong sides, both reaching in to the middle. A
    part off the centre line whose own extent crosses to the other side of
    the 'Mech, where its mirror twin would not, is swapped for the twin."""
    def extent(rid):
        xs = [v[0] for v in run(lib[rid], {}, lib).vert.values()] or [0.0]
        return min(xs), max(xs), len(run(lib[rid], {}, lib).vert)
    def crosses(lo, hi, x):                     # reaches past the centre line, from a side
        return x + hi > 0.0 if x < 0 else x + lo < 0.0

    out = []
    for node, rid, at in parts:
        lo, hi, nv = extent(rid)
        if abs(at[0]) > 0.3 and crosses(lo, hi, at[0]):
            for r in range(460, 521):
                if r == rid or r not in lib:
                    continue
                lo2, hi2, nv2 = extent(r)
                if nv2 == nv and abs(lo2 + hi) < 1e-3 and abs(hi2 + lo) < 1e-3 and not crosses(lo2, hi2, at[0]):
                    rid = r
                    break
        out.append((node, rid, at))
    return out


def bt3_mech(lib, parts, scheme, right, left):
    """A whole 'Mech: the parts hung on its skeleton (render.py's Assembly
    placed them), and its arms. The arms are not in the skeleton: every 'Mech
    draws 516 and 517 at their own shoulder offsets, each choosing one of five
    arms by var 4 / var 6 (the vehicle record's +0x2C / +0x2E) and drawing it
    only while var 44 / var 46, the arm's intact value, is set
    (docs/RENDERING.md, The arms)."""
    out = Mesh()
    for _node, rid, at in parts:
        out.merge(run(lib[rid], {1: scheme}, lib), at)
    for side, (rid, v) in enumerate(zip(ARMS, (right, left))):
        if not 1 <= v <= 5:
            continue
        var = [0] * VARMAX
        var[1] = scheme
        out.merge(evaluate_near(lib[rid], var))                               # the shoulder
        out.merge(evaluate_near(lib[500 + side * 10 + v], var), HANG[side])  # the arm it chose
    return out


def bt3(ti, rom, outdir):
    import render as R
    import vehicles as V
    blob = open(ti, "rb").read()
    lib = M.archive(blob)
    os.makedirs(outdir, exist_ok=True)
    parts = {skel: sides(lib, R.Assembly(blob, lib, skel).parts) for skel in BT3_CHASSIS}
    index, made = {}, {}
    wt = V.weapons(open(rom, "rb").read())
    for k, v in enumerate(V.roster(open(rom, "rb").read())):
        if v.skeleton not in BT3_CHASSIS:
            continue
        right, left = struct.unpack_from(">HH", v.rec, 0x2C)
        name = "%s-%d%d" % (BT3_CHASSIS[v.skeleton], right, left)
        if name not in made:
            base = bt3_mech(lib, parts[v.skeleton], 0, right, left)
            shape = [(tuple(x), m) for x, m in base.poly]
            schemes, same = {}, True
            for p in range(BT3_PAINTS):
                for t in range(BT3_TRIMS):
                    m = bt3_mech(lib, parts[v.skeleton], p * 10 + t, right, left)
                    same &= [(tuple(x), y) for x, y in m.poly] == shape
                    schemes["%d%d" % (p, t)] = {"m%d" % i: colour(c) for i, c in m.mat.items()}
            polys = gltf(base, os.path.join(outdir, name + ".glb"))
            with open(os.path.join(outdir, name + ".json"), "w") as fh:
                json.dump({"model": name, "skeleton": v.skeleton, "arms": [right, left],
                           "scheme": "paint * 10 + trim, as 'PT'", "schemes": schemes}, fh, separators=(",", ":"))
            made[name] = polys
            print("%-12s %d polygons%s" % (name, polys, "" if same else "  (geometry varies by scheme!)"))
        chassis = CHASSIS_NAME[v.skeleton]
        variant = v.name
        for word in (chassis, chassis.upper(), chassis.capitalize(), chassis.lower()):
            variant = variant.replace(word, "")
        guns = {}
        for slot in v.slots:
            if slot[0] < len(wt):
                key = (wt[slot[0]][0], None if slot[2] == 0xFFFF else slot[2])
                guns[key] = guns.get(key, 0) + 1
        index[str(k)] = {"name": v.name, "chassis": chassis, "variant": variant.strip() or v.name,
                         "glb": name + ".glb", "colours": name + ".json",
                         # the vehicle record (tools/vehicles.py): top speed, and the hit locations' armour
                         # and internal structure, summed
                         "stats": [["Top speed", round(v.speed), "kph"],
                                   ["Armour", sum(a for _n, a, _i, _s in v.loc), ""],
                                   ["Structure", sum(i for _n, _a, i, _s in v.loc), ""]],
                         "weapons": [[n, w + ("" if ammo is None else " (%d)" % ammo)]
                                     for (w, ammo), n in sorted(guns.items())]}
    with open(os.path.join(outdir, "index.json"), "w") as fh:
        json.dump({"game": "bt3", "scheme": ["paint", "accent"], "vehicles": index}, fh, indent=1)


RP_ITEMS = ["Boost", "Boost", "Boost", "Chute", "Drop", "Rear view", "Slip", "Light drill", "Medium drill",
            "Heavy drill", "Demolition charge", "Light rivet gun", "Medium rivet gun", "Heavy rivet gun", "Slaver",
            "Slaver", "Dive"]     # the ROM's item table (name, three floats, a count: 20 bytes each)


def rp_stats(rom, k):
    """A racer's record: +0x38 its armour (the damage routine's full health: 72 a Speck, 800 a Mule);
    +0x24, +0x20, +0x1C and +0x34 read as speed, acceleration, agility and mass (by how they run
    across the racers - not measured in a race); from +0x5C, 0x1C apart, its items: an index into
    the item table and how many (-1: no limit)."""
    b = open(rom, "rb").read()
    r = b[RP_TABLE + k * RP_STRIDE:RP_TABLE + (k + 1) * RP_STRIDE]

    def f(o):
        return struct.unpack_from(">f", r, o)[0]
    items = []
    for o in range(0x5C, RP_STRIDE - 8, 0x1C):
        idx, n = struct.unpack_from(">Ii", r, o)
        if idx < len(RP_ITEMS):
            items.append((idx, n))
    boosts = [n for i, n in items if i <= 2]
    weapons = {}
    for i, n in items:
        if i >= 7:
            key = RP_ITEMS[i] + ("" if n < 0 else " (%d)" % n)
            weapons[key] = weapons.get(key, 0) + 1
    return {"stats": [["Armour", round(f(0x38)), ""], ["Speed", round(f(0x24), 1), ""],
                      ["Acceleration", round(f(0x20), 2), ""], ["Agility", round(f(0x1C), 2), ""],
                      ["Mass", round(f(0x34), 2), ""]],
            "weapons": [[n, w] for w, n in sorted(weapons.items())],
            "equipment": (["%d boosts, %d charges each" % (len(boosts), boosts[0])] if boosts else []) +
                         [RP_ITEMS[i] for i, _n in items if i in (3, 16)]}


def rp_racers(rom):
    b = open(rom, "rb").read()
    out = []
    for k in range(RP_COUNT):
        o = RP_TABLE + k * RP_STRIDE
        p = struct.unpack_from(">I", b, o)[0] - ROM_BASE
        name = b[p:b.index(b"\0", p)].decode("latin1")
        body = struct.unpack_from(">I", b, o + 4)[0]
        out.append((k, name, body))
    return out


def rp(ti, rom, outdir):
    blob = open(ti, "rb").read()
    lib = M.archive(blob)
    os.makedirs(outdir, exist_ok=True)
    index = []
    index = {}
    for k, name, body in rp_racers(rom):
        m = run(lib[body], {}, lib, faces=True)
        fn = "racer%02d" % k
        polys = gltf(m, os.path.join(outdir, fn + ".glb"))
        # var 1 is the racer's colour: 1-9 the ROM's RED GREEN BLUE YELLOW WHITE PINK PURPLE GREY AQUA
        schemes = {str(c): {"m%d" % i: colour(x) for i, x in run(lib[body], {1: c}, lib, faces=True).mat.items()}
                   for c in range(10)}
        with open(os.path.join(outdir, fn + ".json"), "w") as fh:
            json.dump({"racer": name, "model": body, "scheme": "colour, 1-9", "schemes": schemes}, fh,
                      separators=(",", ":"))
        index[str(k)] = dict({"name": name, "glb": fn + ".glb", "colours": fn + ".json"}, **rp_stats(rom, k))
        print("%2d %-20s model %3d: %d polygons" % (k, name, body, polys))
    with open(os.path.join(outdir, "index.json"), "w") as fh:
        json.dump({"game": "redplanet", "scheme": ["color"], "vehicles": index}, fh, indent=1)


def selftest():
    # a predicate: var 1 == 23
    w = [0x020, 1, 0x040, 23, 0x200, 0x000]
    var = [0] * VARMAX
    var[1] = 23
    assert pred_eval(w, 0, var, 0) and pred_end(w, 0) == 6
    var[1] = 5
    assert not pred_eval(w, 0, var, 0)
    m = Mesh()
    m.vert = {0: (0, 0, 0), 1: (1, 0, 0), 2: (0, 1, 0)}
    m.poly = [([0, 1, 2], 0)]
    m.mat = {0: (1, 1.0, 0.0, 0.0)}
    import tempfile
    p = os.path.join(tempfile.mkdtemp(), "t.glb")
    assert gltf(m, p) == 1
    with open(p, "rb") as fh:
        assert fh.read(4) == b"glTF"
    print("selftest ok")


def main(argv):
    if argv[1:2] == ["--selftest"]:
        return selftest()
    if argv[1:2] == ["bt3"] and len(argv) == 5:
        return bt3(argv[2], argv[3], argv[4])
    if argv[1:2] == ["rp"] and len(argv) == 5:
        return rp(argv[2], argv[3], argv[4])
    print(__doc__)
    return 2


if __name__ == "__main__":
    sys.exit(main(sys.argv) or 0)
