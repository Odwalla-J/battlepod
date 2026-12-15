#!/usr/bin/env python3
"""Red Planet 4's racers as glTF, for the Mech Bay.

The 2012 release keeps its models as DirectX text .X files in VIDEO\\, and its
archive (RPL4.RES) says how a racer is made of them:

  * vehicle.tbl (in the archive): each racer's family - bug=su, mule=mu ...
  * VIDEO\\<family>N.SKL: the family's skeleton - the body (<family>n.bgf =
    <FAMILY>N.X) at the root, and joints, each an offset from its parent,
    some carrying an engine pod (vrn.bgf / vln.bgf, plt.bgf / prt.bgf).
  * the body comes as N (no badge), S and T (a badge decal, `vrsun8` or
    `vtgrs8`, where the [badge] table's kind says - bs or ct); A, B and C
    are its damaged states. The engine pods: VRN/VLN with an N body, VRT/VLT
    with a badged one (the model record's slots).
  * [badge] substitutes the decal texture: vrsun/vtgrs -> v<badge code>.
  * Faces are drawn from both sides, as the game does (a share of them wind
    the other way round).
  * The textures are grey; a racer's colour is its materials' tint - the
    orange ones in the .X files are the paint (the darker orange its shade).
    The release's own colour values are not in the archive (its [color]
    table names textures this release does not have), so the colours here
    are close, not the game's numbers.

DirectX is left-handed, y up; glTF right-handed: x is negated, which also
and the faces are written the other way round (measured: these files wind their outsides
clockwise in glTF's space once x is negated).
Models stand on y = 0, centred.

usage:
  rp4gltf.py <rp4 game dir> <out dir>
"""
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

BADGES = {  # the archive's [badge] table: value -> (texture code, body variant)
    "None": ("none", "n"), "Celtic": ("celt", "s"), "Desert": ("dsrt", "t"), "Flames": ("flms", "s"),
    "Giraffe": ("girf", "s"), "Hawaii": ("hwii", "t"), "Korean": ("kron", "t"), "Lightning": ("ltng", "s"),
    "Razzle Dazzle": ("razz", "t"), "Rising Sun": ("rsun", "s"), "Tiger Stripe": ("tgrs", "t")}
# The racers the setup offers that vehicle.tbl leaves out, by their body.
EXTRA = {"quark": "lu", "proton": "lu", "wasp": "sa"}
COLOURS = {  # approximate: see above
    "Red": (0.80, 0.08, 0.05), "Blue": (0.08, 0.22, 0.85), "Green": (0.10, 0.62, 0.12),
    "White": (0.88, 0.88, 0.86), "Pink": (0.95, 0.45, 0.65), "Aqua": (0.05, 0.75, 0.78),
    "Yellow": (0.92, 0.78, 0.08), "Purple": (0.45, 0.12, 0.65), "Black": (0.07, 0.07, 0.08)}
PAINT = (0.849, 0.485841, 0.0)          # the .X files' paint colour


def slug(v):
    return re.sub(r"[^a-z0-9]", "", v.lower())


# ------------------------------------------------------------------ .X (text)

TOKEN = re.compile(r'"[^"]*"|[{};,]|[^\s{};,"]+')


def parse_x(text):
    """The data objects of a text .X file, as (kind, name, items) trees: an
    item is a number, a string, a child object, or a {reference}."""
    if text.startswith("xof "):
        text = text.split("\n", 1)[1]                   # the header: xof 0303txt 0032
    toks = TOKEN.findall(re.sub(r"(//|#)[^\n]*", "", text))
    pos = 0

    def obj():
        nonlocal pos
        kind = toks[pos]
        pos += 1
        name = None
        if toks[pos] != "{":
            name = toks[pos]
            pos += 1
        pos += 1                                    # {
        items = []
        while toks[pos] != "}":
            t = toks[pos]
            if t in (";", ","):
                pos += 1
            elif t == "{":                                      # { Name }: a reference
                items.append(("ref", toks[pos + 1]))
                pos += 3
            elif t.startswith('"'):
                items.append(t.strip('"'))
                pos += 1
            elif _num(t):
                items.append(float(t))
                pos += 1
            else:                                               # a child object
                items.append(obj())
        pos += 1                                    # }
        return (kind, name, items)

    out = []
    while pos < len(toks):
        if toks[pos] == "template":
            while toks[pos] != "}":
                pos += 1
            pos += 1
            continue
        if toks[pos] in (";", ","):
            pos += 1
            continue
        out.append(obj())
    return out


def _num(t):
    try:
        float(t)
        return True
    except ValueError:
        return False


def matmul(a, b):
    return [sum(a[r * 4 + k] * b[k * 4 + c] for k in range(4)) for r in range(4) for c in range(4)]


IDENT = [1.0 if r == c else 0.0 for r in range(4) for c in range(4)]


def meshes(tree, m=IDENT):
    """Every Mesh in the file with the frames' transform over it (DirectX row
    vectors: v' = v * M)."""
    for kind, _name, items in tree:
        if kind == "Frame":
            local = IDENT
            for it in items:
                if isinstance(it, tuple) and it[0] == "FrameTransformMatrix":
                    local = [x for x in it[2] if isinstance(x, float)][:16]
            yield from meshes([i for i in items if isinstance(i, tuple) and i[0] != "ref"], matmul(local, m))
        elif kind == "Mesh":
            yield items, m


def read_mesh(items, m):
    nums = [x for x in items if isinstance(x, float)]
    nv = int(nums[0])
    verts = [tuple(nums[1 + i * 3:4 + i * 3]) for i in range(nv)]
    k = 1 + nv * 3
    nf = int(nums[k])
    k += 1
    faces = []
    for _ in range(nf):
        n = int(nums[k])
        faces.append([int(x) for x in nums[k + 1:k + 1 + n]])
        k += 1 + n
    uv, mats, face_mat = None, [], [0] * nf
    for it in items:
        if not isinstance(it, tuple):
            continue
        if it[0] == "MeshTextureCoords":
            v = [x for x in it[2] if isinstance(x, float)]
            uv = [(v[1 + i * 2], v[2 + i * 2]) for i in range(int(v[0]))]
        elif it[0] == "MeshMaterialList":
            v = [x for x in it[2] if isinstance(x, float)]
            nm, nfi = int(v[0]), int(v[1])
            face_mat = [int(x) for x in v[2:2 + nfi]]
            if nfi == 1:
                face_mat = face_mat * nf
            for sub in it[2]:
                if isinstance(sub, tuple) and sub[0] == "Material":
                    c = [x for x in sub[2] if isinstance(x, float)]
                    tex = None
                    for t in sub[2]:
                        if isinstance(t, tuple) and t[0] == "TextureFilename":
                            tex = next((s for s in t[2] if isinstance(s, str)), None)
                    mats.append({"rgb": tuple(c[:3]), "a": c[3], "tex": tex})
    # the frame transform
    out = []
    for x, y, z in verts:
        out.append((x * m[0] + y * m[4] + z * m[8] + m[12], x * m[1] + y * m[5] + z * m[9] + m[13],
                    x * m[2] + y * m[6] + z * m[10] + m[14]))
    return {"v": out, "f": faces, "uv": uv, "mats": mats, "fm": face_mat}


def load_x(path):
    with open(path, encoding="latin1") as fh:
        tree = parse_x(fh.read())
    return [read_mesh(items, m) for items, m in meshes(tree)]


def read_skl(path):
    sec, cur = {}, None
    with open(path, encoding="latin1") as fh:
        for line in fh:
            line = line.split("//")[0].strip()
            if line.startswith("["):
                cur = sec.setdefault(line.strip("[]"), {})
            elif "=" in line and cur is not None:
                k, v = line.split("=", 1)
                cur.setdefault(k.strip(), []).append(v.strip())
    return sec


def joints(skl):
    """Each joint carrying a model: (object, position) at the rest pose."""
    def where(name):
        s = skl.get(name, {})
        p = [float((s.get(k) or ["0"])[0]) for k in ("tranx", "trany", "tranz")]
        par = (s.get("parent") or [None])[0]
        if par and par != "ROOT" and par in skl:
            q = where(par)
            p = [p[i] + q[i] for i in range(3)]
        return p
    out = []
    for name, s in skl.items():
        if name.startswith("joint") and s.get("Object"):
            out.append((s["Object"][0], where(name)))
    return out


# ------------------------------------------------------------------ glTF

def glb(parts, video, path, decal, swap):
    """parts: (mesh, offset). A primitive per (mesh, material); textures embedded."""
    allv = [(v[0] + o[0], v[1] + o[1], v[2] + o[2]) for m, o in parts for v in m["v"]]
    cx = (min(v[0] for v in allv) + max(v[0] for v in allv)) / 2
    cz = (min(v[2] for v in allv) + max(v[2] for v in allv)) / 2
    by = min(v[1] for v in allv)
    bin_ = bytearray()
    views, accessors, prims, materials, textures, images = [], [], [], [], [], []
    image_of, tints = {}, {}

    def blob(data, target=None):
        off = len(bin_)
        bin_.extend(data)
        bin_.extend(b"\0" * (-len(bin_) % 4))
        v = {"buffer": 0, "byteOffset": off, "byteLength": len(data)}
        if target:
            v["target"] = target
        views.append(v)
        return len(views) - 1

    def texture(name):
        name = swap(name)
        if name not in image_of:
            f = os.path.join(video, name)
            if not os.path.isfile(f):
                image_of[name] = None
            else:
                with open(f, "rb") as fh:
                    images.append({"bufferView": blob(fh.read()), "mimeType": "image/png", "name": name})
                textures.append({"source": len(images) - 1, "sampler": 0})
                image_of[name] = len(textures) - 1
        return image_of[name]

    for mesh, off in parts:
        for mi, mat in enumerate(mesh["mats"] or [{"rgb": (0.6, 0.6, 0.6), "a": 1, "tex": None}]):
            pos, uvs = [], []
            for fi, face in enumerate(mesh["f"]):
                if mesh["fm"][fi] != mi:
                    continue
                for k in range(1, len(face) - 1):
                    for vi in (face[0], face[k + 1], face[k]):     # (measured: outward this way round)
                        x, y, z = mesh["v"][vi]
                        pos.extend((-(x + off[0] - cx), y + off[1] - by, z + off[2] - cz))
                        uvs.extend(mesh["uv"][vi] if mesh["uv"] else (0.0, 0.0))
            if not pos:
                continue
            n = len(pos) // 3
            a_pos = len(accessors)
            accessors.append({"bufferView": blob(struct.pack("<%df" % len(pos), *pos), 34962), "componentType": 5126,
                              "count": n, "type": "VEC3", "min": [min(pos[i::3]) for i in range(3)],
                              "max": [max(pos[i::3]) for i in range(3)]})
            accessors.append({"bufferView": blob(struct.pack("<%df" % len(uvs), *uvs), 34962), "componentType": 5126,
                              "count": n, "type": "VEC2"})
            r, g, b = mat["rgb"]
            paint = r > 0.25 and b < 0.05 and g < r * 0.75          # the orange: the racer's paint
            name = "t%d" % len(materials) if paint else "m%d" % len(materials)
            if paint:
                tints[name] = (r / PAINT[0] + g / PAINT[1]) / 2 if PAINT[1] else 1
            mt = {"name": name, "doubleSided": True,      # (the game draws both sides: a quarter of the faces wind in)
                  "pbrMetallicRoughness": {"baseColorFactor": [c ** 2.2 for c in (r, g, b)] + [1.0],
                                           "metallicFactor": 0.25, "roughnessFactor": 0.6}}
            t = texture(mat["tex"]) if mat["tex"] else None
            if t is not None:
                mt["pbrMetallicRoughness"]["baseColorTexture"] = {"index": t}
                if decal(mat["tex"]):
                    mt["alphaMode"] = "MASK"
            materials.append(mt)
            prims.append({"attributes": {"POSITION": a_pos, "TEXCOORD_0": a_pos + 1}, "material": len(materials) - 1})
    doc = {"asset": {"version": "2.0", "generator": "battlepod rp4gltf.py"}, "scene": 0,
           "scenes": [{"nodes": [0]}], "nodes": [{"mesh": 0}], "meshes": [{"primitives": prims}],
           "materials": materials, "accessors": accessors, "bufferViews": views,
           "buffers": [{"byteLength": len(bin_)}],
           "samplers": [{"magFilter": 9729, "minFilter": 9987, "wrapS": 10497, "wrapT": 10497}]}
    if textures:
        doc["textures"], doc["images"] = textures, images
    js = json.dumps(doc, separators=(",", ":")).encode()
    js += b" " * (-len(js) % 4)
    with open(path, "wb") as fh:
        fh.write(struct.pack("<III", 0x46546C67, 2, 12 + 8 + len(js) + 8 + len(bin_)))
        fh.write(struct.pack("<II", len(js), 0x4E4F534A) + js)
        fh.write(struct.pack("<II", len(bin_), 0x004E4942) + bytes(bin_))
    return sum(p["count"] for p in accessors[::2]) // 3, tints


def hexc(c):
    return "#%02x%02x%02x" % tuple(max(0, min(255, int(round(x * 255)))) for x in c)


SYSTEMS = {"RivetGun": "Rivet gun", "LaserGun": "Laser", "DemopackDropper": "Demolition pack dropper"}


def racer_systems(res):
    """Each racer's weapons and boosters, as its records in the archive name them. The racer list is a
    run of 0x60-byte entries (from bug on: +0x10 a count, +0x14 that many resource numbers, +0x40
    the key); the resources it names hold its systems' names, each before a SimulationState (NUL-separated).
    Rivet gun 1 and 2 are two guns; a bare RivetGun is one."""
    b = open(res, "rb").read()
    n = struct.unpack_from("<I", b, 8)[0]
    offs = struct.unpack_from("<%dI" % n, b, 12)

    def ent(k):
        return b[offs[k]:(offs[k + 1] if k + 1 < n else len(b))]
    o = b.find(b"bug\0") - 0x40                  # (the list's first racer)
    out = {}
    while True:
        key = b[o + 0x40:o + 0x58].split(b"\0")[0]
        if not key or not key.isalnum():
            break
        cnt = struct.unpack_from("<I", b, o + 0x10)[0]
        names = set()
        for r in struct.unpack_from("<%dI" % cnt, b, o + 0x14):
            if r < n:
                names |= {m.group(1).decode() for m in re.finditer(rb"([A-Z][A-Za-z]+[0-9]?)\x00\x0f\x00\x00\x00SimulationState", ent(r))}
        weapons = {}
        for s in names:
            base = s.rstrip("0123456789")
            if base in SYSTEMS:
                weapons[SYSTEMS[base]] = weapons.get(SYSTEMS[base], 0) + 1
        boosts = sum(1 for s in names if s.startswith("Booster"))
        if weapons or boosts:
            out[key.decode()] = {"weapons": [[k, w] for w, k in sorted(weapons.items())],
                                 "equipment": (["%d boosters" % boosts] if boosts else []) +
                                              (["Chute"] if "Chute" in names else [])}
        o += 0x60
    return out


def vehicle_table(res):
    b = open(res, "rb").read()
    i = b.find(b"[vehicle]")
    out = {}
    for line in b[i:i + 1200].split(b"\0")[1:]:
        if not line or line.startswith(b"["):
            break
        k, _, v = line.decode("latin1").partition("=")
        out[k] = v
    return out


def main(argv):
    if len(argv) != 3:
        print(__doc__)
        return 2
    game, outdir = argv[1], argv[2]
    video = os.path.join(game, "VIDEO")
    os.makedirs(outdir, exist_ok=True)
    table = vehicle_table(os.path.join(game, "RPL4.RES"))
    table.update({k: v for k, v in EXTRA.items() if k not in table})
    sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), ".."))
    from teslatech.games import rp4 as adapter
    families = sorted(set(table.values()))
    for fam in families:
        skl = read_skl(os.path.join(video, fam.upper() + "N.SKL"))
        pods = joints(skl)
        for badge, (code, kind) in BADGES.items():
            body = load_x(os.path.join(video, (fam + kind).upper() + ".X"))
            parts = [(m, (0.0, 0.0, 0.0)) for m in body]
            for obj, at in pods:
                stem = obj.split(".")[0].upper()
                if kind != "n" and stem[-1] == "N" and os.path.isfile(os.path.join(video, stem[:-1] + "T.X")):
                    stem = stem[:-1] + "T"
                f = os.path.join(video, stem + ".X")
                if os.path.isfile(f):
                    parts += [(m, at) for m in load_x(f)]

            def swap(name, code=code):
                low = name.lower()
                if code != "none" and (low.startswith("vrsun") or low.startswith("vtgrs")):
                    return "v" + code + low[5:]
                return name

            def decal(name):
                low = name.lower()
                return low.startswith("vrsun") or low.startswith("vtgrs")
            name = "%s-%s" % (fam, slug(badge))
            tris, tints = glb(parts, video, os.path.join(outdir, name + ".glb"), decal, swap)
            schemes = {c: {t: hexc([x * k for x in rgb]) for t, k in tints.items()} for c, rgb in COLOURS.items()}
            with open(os.path.join(outdir, name + ".json"), "w") as fh:
                json.dump({"model": name, "scheme": "colour (approximate)", "schemes": schemes}, fh,
                          separators=(",", ":"))
        print("%s: %d pods, e.g. %s %d triangles" % (fam, len(pods), name, tris))
    systems = racer_systems(os.path.join(game, "RPL4.RES"))
    groups = {v[0]: (v[1], v[2] if len(v) > 2 else v[1]) for v in adapter.VEHICLES}
    index = {}
    for key, (label, group) in groups.items():
        fam = table.get(key)
        if not fam:
            continue
        index[key] = {"name": label, "chassis": group, "variant": label,
                      "glb": "%s-{badge}.glb" % fam, "colours": "%s-{badge}.json" % fam}
        if key in systems:
            index[key].update(systems[key])
    with open(os.path.join(outdir, "index.json"), "w") as fh:
        json.dump({"game": "rp4", "scheme": ["color"], "vehicles": index}, fh, indent=1)
    print("%d racers" % len(index))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv) or 0)
