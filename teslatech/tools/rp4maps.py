"""Red Planet 4's track maps, drawn from the game's own radar data.

    python teslatech/tools/rp4maps.py [the game's folder] [where the pictures go] [track ...]
    (by default <root>\\rp4\\game and <root>\\rp4\\art\\maps, every track the console offers)

The game's archive (RPL4.RES) has, for each track, its pieces - which one, where, how turned - and
for each piece the line drawing its radar shows. This puts the two together: the whole track from
above as the radar draws it, in the radar's own palette (GAUGE\\SECPAL.PCC), with the score zones
and the drop zone marked. The pictures are the game's: they stay in the installed copy, not in git.

The archive: at +8 how many resources, then their offsets. A resource's header is its number, type,
name (32 bytes), two words, and where its data is and how long. Used here:
    14  a track: a count, then a record per object, its length first; at +0x28 the piece (a resource
        number), +0x30 its place (x y z, meters), +0x3C its turn (a quaternion x y z w); a score
        zone's number at +0x4C, a drop zone's name there and its places from +0x70
     1  a piece: its name is its radar drawing's
    18  a radar drawing: corners (a count, x y z each), levels of detail (a count, the meters per
        pixel each is good to), then per level its lines (a count; a word, the color, a word, a
        count, the corners' numbers)"""
import os
import struct
import sys

from PIL import Image, ImageDraw, ImageFont

HERE = os.path.dirname(os.path.abspath(__file__))
SIZE, OVER, EDGE = 768, 2, 44       # the picture's side; drawn this many times larger; its margin
STRETCH = 3.0                       # a long straight track is widened up to this, or it would be a thread
LIGHT = 1.9                         # the radar's colors, made for a dark cockpit, brightened for the console's small picture
SCORE, DROP = (255, 176, 64), (120, 255, 150)
BACK, GRID = (5, 14, 11), (14, 44, 32)


class Archive:
    def __init__(self, path):
        with open(path, "rb") as f:
            b = self.b = f.read()
        self.by_id, self.by_name = {}, {}
        for o in struct.unpack_from("<%dI" % struct.unpack_from("<I", b, 8)[0], b, 12):
            if o:
                num, kind = struct.unpack_from("<II", b, o)
                name = b[o + 8:o + 40].split(b"\0")[0].decode("latin1").lower()
                at, size = struct.unpack_from("<II", b, o + 48)
                self.by_id[num] = (kind, name)
                self.by_name[kind, name] = b[at:at + size]

    def track(self, key):
        """(pieces, score zones, drop zones): a piece is (name, place, turn), a zone (its number or name, place)."""
        d, o = self.by_name[14, key], 4
        pieces, scores, drops = [], [], []
        for _ in range(struct.unpack_from("<I", d)[0]):
            size, = struct.unpack_from("<I", d, o)
            if size < 76 or o + size > len(d):
                raise ValueError("%s: a record of %d bytes at %d" % (key, size, o))
            num, = struct.unpack_from("<I", d, o + 0x28)
            place, turn = struct.unpack_from("<3f", d, o + 0x30), struct.unpack_from("<4f", d, o + 0x3C)
            name = self.by_id.get(num, (0, ""))[1]
            if name:
                pieces.append((name, place, turn))
                if name in ("sc500", "sc50"):
                    scores.append((struct.unpack_from("<I", d, o + 0x4C)[0], place))
            elif size > 140:                # (the 140-byte ones are single places, for other scenarios)
                n, = struct.unpack_from("<I", d, o + 0x6C)
                spots = [struct.unpack_from("<3f", d, o + 0x70 + 28 * i) for i in range(n)]
                drops.append((d[o + 0x4C:o + 0x6C].split(b"\0")[0].decode("latin1"), [sum(c) / n for c in zip(*spots)]))
            o += size
        return pieces, scores, drops

    def drawing(self, name):
        """[(meters per pixel, [(color, [(x, y, z) ...]) ...]) ...], or none: the radar does not show it."""
        d = self.by_name.get((18, name))
        if not d:
            return []
        n, = struct.unpack_from("<I", d)
        pts, o = [struct.unpack_from("<3f", d, 4 + 12 * i) for i in range(n)], 4 + 12 * n
        levels, = struct.unpack_from("<I", d, o)
        upto, o = struct.unpack_from("<%df" % levels, d, o + 4), o + 4 + 4 * levels
        out = []
        for lim in upto:
            lines, o = [], o + 4
            for _ in range(struct.unpack_from("<I", d, o - 4)[0]):
                _, color, _, k = struct.unpack_from("<4I", d, o)
                lines.append((color, [pts[i] for i in struct.unpack_from("<%dI" % k, d, o + 16)]))
                o += 16 + 4 * k
            out.append((lim, lines))
        return out


def turned(p, q):
    """A point turned by a quaternion."""
    x, y, z, w = q
    tx, ty, tz = 2 * (y * p[2] - z * p[1]), 2 * (z * p[0] - x * p[2]), 2 * (x * p[1] - y * p[0])
    return (p[0] + w * tx + y * tz - z * ty, p[1] + w * ty + z * tx - x * tz, p[2] + w * tz + x * ty - y * tx)


def draw(res, key, palette, font):
    pieces, scores, drops = res.track(key)
    shapes = []                             # (height, levels), a level (meters per pixel, [(color, [(x, z)])])
    for name, place, turn in pieces:
        lv = [(lim, [(c, [(q[0] + place[0], q[2] + place[2]) for q in (turned(p, turn) for p in ln)]) for c, ln in lines])
              for lim, lines in res.drawing(name)]
        if lv:
            shapes.append((place[1], lv))
    if not shapes:
        raise ValueError("%s: nothing the radar shows" % key)
    pts = [p for _, lv in shapes for _, ls in lv for _, ln in ls for p in ln]
    x0, x1, z0, z1 = min(p[0] for p in pts), max(p[0] for p in pts), min(p[1] for p in pts), max(p[1] for p in pts)
    room = (SIZE - 2 * EDGE) * OVER
    s = room / max(x1 - x0, z1 - z0)
    across = min(STRETCH, max(1.0, 0.36 * room / (s * max(1.0, min(x1 - x0, z1 - z0)))))
    sx, sz = (s * across, s) if x1 - x0 < z1 - z0 else (s, s * across)
    mid = SIZE * OVER / 2

    def at(x, z):                           # (from above, +z up the picture: +x is to the left, as in the game's own guide)
        return mid - (x - (x0 + x1) / 2) * sx, mid - (z - (z0 + z1) / 2) * sz
    im = Image.new("RGB", (SIZE * OVER,) * 2, BACK)
    dr = ImageDraw.Draw(im)
    for m in range(-20000, 20001, 500):     # (every 500 m)
        for a, b in (((m, -20000), (m, 20000)), ((-20000, m), (20000, m))):
            dr.line([at(*a), at(*b)], fill=GRID, width=OVER)
    for _, lv in sorted(shapes, key=lambda v: v[0]):
        lines = next((ls for lim, ls in lv if OVER / s <= lim), lv[-1][1])
        for color, ln in lines:
            dr.line([at(*p) for p in ln], fill=palette[color], width=OVER * 3, joint="curve")
    seen = [tuple(v / OVER for v in at(*p)) for p in pts]
    im = im.resize((SIZE, SIZE), Image.LANCZOS)
    dr = ImageDraw.Draw(im)
    for text, (x, _, z), ink in [("ZONE %d" % n, p, SCORE) for n, p in scores] + [("DROP", p, DROP) for _, p in drops]:
        x, y = (v / OVER for v in at(x, z))
        dr.ellipse([x - 11, y - 11, x + 11, y + 11], outline=ink, width=5)
        w = dr.textlength(text, font=font)
        gap = 44 if ink == DROP else max(44, 240 * sx / OVER + 14)
        under = [sum(1 for px, py in seen if abs(py - y) < 24 and lo < px < lo + w) for lo in (x + gap, x - gap - w)]
        right = x + gap + w < SIZE - 8 and (under[0] <= under[1] or x - gap - w < 8)       # (where it hides less track)
        tx = x + gap if right else x - gap - w
        ty = min(max(y, 30), SIZE - 30)
        dr.line([(x + 13, y), (tx - 8, ty)] if right else [(x - 13, y), (tx + w + 8, ty)], fill=ink, width=4)
        dr.text((tx, ty), text, font=font, fill=ink, anchor="lm", stroke_width=5, stroke_fill=BACK)
    return im


def main(argv):
    root = os.path.dirname(os.path.dirname(os.path.dirname(HERE)))
    sys.path.insert(0, os.path.dirname(os.path.dirname(HERE)))
    from teslatech.games import rp4
    game = argv[0] if argv else os.path.join(root, "rp4", "game")
    out = argv[1] if len(argv) > 1 else os.path.join(root, "rp4", "art", "maps")
    res = Archive(os.path.join(game, "RPL4.RES"))
    pal = Image.open(os.path.join(game, "GAUGE", "SECPAL.PCC")).getpalette()
    palette = [tuple(min(255, int(v * LIGHT)) for v in pal[i:i + 3]) for i in range(0, 768, 3)]
    font = ImageFont.truetype(os.path.join(os.path.dirname(HERE), "console", "web", "Michroma.ttf"), 38)
    os.makedirs(out, exist_ok=True)
    for key, name in rp4.MAPS:
        if len(argv) < 3 or key in argv[2:]:
            draw(res, key, palette, font).save(os.path.join(out, key + ".png"), optimize=True)
            print("%s  %s" % (key, name))


if __name__ == "__main__":
    main(sys.argv[1:])
