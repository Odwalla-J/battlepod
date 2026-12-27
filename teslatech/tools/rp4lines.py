"""The racing lines Red Planet 4's CPU racers follow, worked out from the tracks' own walls.

    python teslatech/tools/rp4lines.py [-g the game's folder] [track ...]
    (by default <root>\\rp4\\game, and every track the console offers)

Writes teslatech\\games\\rp4lines\\<track>.json: {"legs": [leg ...]}, a leg from the drop zone to
the first score zone, then from each zone to the next and round again: a point every 5 m,
[x, y, z, room to the left, room to the right], y the floor's height, meters throughout; and
"doors", the places of its doors (they open as a racer comes to them, in about 4 s).

Used of the game's archive (rp4maps.py reads it):
     1  a piece: a count, then the numbers of its parts
     9  its solids, 60 bytes each: +4 x0 x1 y0 y1 z0 z1, +52 the shape - 0 a block; 4 to 7 a ramp,
        full to -z -x +z +x; 8 to 11 the same upside down (a sloping ceiling); 12 to 15 a corner
        filled in, seen from above; the others are taken as blocks - and +56 what it is made of
The floor is looked at in cells of 4 m."""
import heapq
import json
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.dirname(os.path.dirname(HERE)))
from teslatech.common import conf  # noqa: E402
from teslatech.games import rp4  # noqa: E402
from teslatech.tools.rp4maps import Archive, turned  # noqa: E402

CELL, HEAD, STEP = 4.0, 5.0, 2.6        # a cell's side; the headroom a racer needs; the step it rides up
EVERY, WIDEST = 5.0, 15.0               # the line's points; the most room looked for beside it
OUT = os.path.join(os.path.dirname(HERE), "games", "rp4lines")
NEXT = ((1, 0, 1), (-1, 0, 1), (0, 1, 1), (0, -1, 1), (1, 1, 1.414), (1, -1, 1.414), (-1, 1, 1.414), (-1, -1, 1.414))


DOWN, UP, NORTH, WEST, SOUTH, EAST = (0, -1, 0), (0, 1, 0), (0, 0, -1), (-1, 0, 0), (0, 0, 1), (1, 0, 0)
WEDGES = {4: (NORTH, DOWN), 5: (WEST, DOWN), 6: (SOUTH, DOWN), 7: (EAST, DOWN),        # the two sides it is full to
          8: (NORTH, UP), 9: (WEST, UP), 10: (SOUTH, UP), 11: (EAST, UP),
          12: (EAST, NORTH), 13: (WEST, NORTH), 14: (WEST, SOUTH), 15: (EAST, SOUTH)}


class Solid:
    """A solid as the planes around it, (outward normal, how far out), placed in the world."""

    def __init__(self, d, at, q):
        lo = struct.unpack_from("<6f", d, 4)[0::2]
        hi = struct.unpack_from("<6f", d, 4)[1::2]
        shape, = struct.unpack_from("<I", d, 52)
        mid, half = [(a + b) / 2 for a, b in zip(lo, hi)], [max(.05, (b - a) / 2) for a, b in zip(lo, hi)]
        planes = [(n, abs(sum(a * h for a, h in zip(n, half)))) for n in (DOWN, UP, NORTH, WEST, SOUTH, EAST)]
        self.ramp = False
        if shape in WEDGES:                     # cut from edge to edge, through the middle
            a, b = WEDGES[shape]
            n = [-(x + y) / h for x, y, h in zip(a, b, half)]
            size = math.sqrt(sum(c * c for c in n))
            n = [c / size for c in n]
            up = turned(n, q)[1]
            if not 0 < up < .72:                # (as good as a wall: left as a block)
                planes.append((n, 0.0))
                self.ramp = up > 0
        mid = turned(mid, q)
        mid = [a + b for a, b in zip(mid, at)]
        self.planes = [(w, sum(a * b for a, b in zip(w, mid)) + d) for w, d in ((turned(n, q), d) for n, d in planes)]
        corners = [turned([h * s for h, s in zip(half, k)], q) for k in
                   ((1, 1, 1), (1, 1, -1), (1, -1, 1), (1, -1, -1), (-1, 1, 1), (-1, 1, -1), (-1, -1, 1), (-1, -1, -1))]
        self.x0, self.x1 = (mid[0] + f(c[0] for c in corners) for f in (min, max))
        self.z0, self.z1 = (mid[2] + f(c[2] for c in corners) for f in (min, max))

    def span(self, x, z):
        """(low, high) of it over a point, or none."""
        lo, hi = -1e9, 1e9
        for (a, b, c), d in self.planes:
            left = d - a * x - c * z
            if abs(b) < 1e-3:
                if left < -.01:
                    return None
            elif b > 0:
                hi = min(hi, left / b)
            else:
                lo = max(lo, left / b)
        return (lo, hi) if hi > lo else None

    def over(self, c):
        """(low, high) of it in a cell: at the cell's middle, or the nearest it comes to it."""
        x, z = (min(max((c[i] + .5) * CELL, a + .02), b - .02) for i, a, b in ((0, self.x0, self.x1), (1, self.z0, self.z1)))
        s = self.span(x, z)
        if s or len(self.planes) == 6 and max(abs(p[0][0]) for p in self.planes) > .99:
            return s
        for a, b in ((-1, -1), (1, -1), (-1, 1), (1, 1)):       # (at a slant, or cut: its corners)
            s = self.span(x + a * CELL * .3, z + b * CELL * .3)
            if s:
                return s
        return None


class Track:
    def __init__(self, arc, key):
        pieces, self.zones, self.drops = arc.track(key)
        self.zones.sort()                       # (they count in their numbers' order, not the file's)
        self.grid, self.kept, self.near_wall = {}, {}, {}
        self.doors = [[round(v, 1) for v in at] for name, at, _ in pieces if name == "drw"]
        for name, at, q in pieces:
            for d in self.solids(arc, name):
                self.put(Solid(d, at, q))

    @staticmethod
    def solids(arc, name):
        d = arc.by_name.get((1, name), b"\0\0\0\0")
        for i in struct.unpack_from("<%dI" % struct.unpack_from("<I", d)[0], d, 4):
            r = arc.by_id.get(i)
            if r and r[0] == 9 and r[1] not in ("wcircle", "cld"):
                s = arc.by_name[r]
                for o in range(0, len(s) - 59, 60):
                    if struct.unpack_from("<2I", s, o + 52) != (2, 5):  # (the round pools: racers go through them)
                        yield s[o:o + 60]

    def put(self, b):
        for i in range(math.floor((b.x0 + .01) / CELL), math.floor((b.x1 - .01) / CELL) + 1):
            for j in range(math.floor((b.z0 + .01) / CELL), math.floor((b.z1 - .01) / CELL) + 1):
                self.grid.setdefault((i, j), []).append(b)

    def cell(self, c):
        """(what is solid there [(low, high)], its floors, whether a ramp is there)"""
        if c not in self.kept:
            out, ramp = [], False
            for b in self.grid.get(c, ()):
                s = b.over(c)
                if s:
                    out.append(s)
                    ramp = ramp or b.ramp
            floors = [t for t in sorted({round(t, 2) for _, t in out})
                      if not any(hi > t + .05 and lo < t + HEAD for lo, hi in out)]
            self.kept[c] = out, floors, ramp
        return self.kept[c]

    def floor(self, c, y, up=STEP):
        """The floor ridden on coming from height y, or none."""
        solid, floors, _ = self.cell(c)
        best = None
        for f in floors:
            if f <= y + up and not (f < y - 1 and any(hi > f + .1 and lo < y + 1 for lo, hi in solid)):
                best = f if best is None or f > best else best
        return best

    def under(self, at):
        """(the cell, the floor) a racer let go at a place comes down on, or the nearest to it."""
        c, near = (math.floor(at[0] / CELL), math.floor(at[2] / CELL)), []
        for a in range(-10, 11):
            for b in range(-10, 11):
                f = [f for f in self.cell((c[0] + a, c[1] + b))[1] if f <= at[1] + 1]
                if f:
                    near.append((math.hypot(a, b), (c[0] + a, c[1] + b), max(f)))
        return min(near)[1:] if near else (c, None)

    def edge(self, c, y):
        """0..1.15: how near a wall or a drop is"""
        k = c, round(y)
        if k not in self.near_wall:
            r = 0.0
            for d in (1, 2, 3):
                for a, b, _ in NEXT:
                    f = self.floor((c[0] + a * d, c[1] + b * d), y, STEP + 1.2 * d)
                    if f is None or f < y - 6:
                        r = max(r, 1.6 - .45 * d if d < 3 else .15)
            self.near_wall[k] = r
        return self.near_wall[k]

    def way(self, at, goal, up=STEP, most=900000):
        """[(x, y, z) ...] from a place to a zone, or none."""
        c0, y0 = self.under(at)
        if y0 is None:
            return None
        gx, gz = goal[0] / CELL, goal[2] / CELL

        def left(c):
            return math.hypot(max(0, abs(c[0] - gx) - 3), max(0, abs(c[1] - gz) - 3))
        s0 = c0, round(y0)
        cost, high, back, todo, done = {s0: 0}, {s0: y0}, {s0: None}, [(left(c0), s0)], set()
        while todo:
            u = heapq.heappop(todo)[1]
            if u in done:
                continue
            done.add(u)
            c, y = u[0], high[u]
            if left(c) <= 0 and -6 < y - goal[1] < 90:       # (a zone is 100 m high)
                out = []
                while u:
                    out.append(((u[0][0] + .5) * CELL, high[u], (u[0][1] + .5) * CELL))
                    u = back[u]
                return out[::-1]
            if len(done) > most:
                return None
            for a, b, w in NEXT:
                n = c[0] + a, c[1] + b
                f, sides = self.floor(n, y, up), ((c[0] + a, c[1]), (c[0], c[1] + b))
                moves = []
                for f in {f, self.floor(n, y)} - {None}:
                    if a and b and any(self.floor(s, y, up) is None for s in sides):
                        break
                    moves.append((f, w * (1 + 9 * self.edge(n, f)) + max(0, y - f - 6) * .3 +
                                  (40 if f > y + STEP else 12 if f > y + 1 and not self.cell(n)[2] else 0)))
                for f, t in moves:
                    v, t = (n, round(f)), cost[u] + t
                    if t < cost.get(v, 1e18):
                        cost[v], high[v], back[v] = t, f, u
                        heapq.heappush(todo, (t + left(n), v))
        return None

    def room(self, x, y, z, ux, uz):
        """How far a racer can keep from the line to one side, at the line's height."""
        d = 0.0
        while d < WIDEST:
            c = math.floor((x + ux * (d + 1)) / CELL), math.floor((z + uz * (d + 1)) / CELL)
            f = self.floor(c, y + .5, 1.0)
            if f is None or f < y - 3:
                break
            d += 1
        return max(0.0, d - 6)                  # (its own half width, and a cell is only roughly so wide)


def spaced(path):
    out, spare = [path[0]], 0.0
    for a, b in zip(path, path[1:]):
        n, t = math.dist(a, b), 0.0
        while spare + n - t >= EVERY:
            t += EVERY - spare
            spare = 0.0
            out.append(tuple(a[i] + (b[i] - a[i]) * t / n for i in range(3)))
        spare += n - t
    for _ in range(5):
        out = [out[0]] + [tuple(.25 * p + .5 * q + .25 * r for p, q, r in zip(*t))
                          for t in zip(out, out[1:], out[2:])] + [out[-1]]
    return out


def lines(track):
    """(the legs, the highest step on each), or none if a zone is out of reach."""
    at, legs, steps = track.drops[0][1], [], []
    for _, goal in track.zones + track.zones[:1]:
        for up in (STEP, 3.4, 4.2, 6, 9, 13):
            p = track.way(at, goal, up)
            if p:
                break
        else:
            return None, None
        at = p[-1]
        legs.append(p)
        steps.append(up)
    out = []
    for leg in map(spaced, legs):
        rows = []
        for i, (x, y, z) in enumerate(leg):
            a, b = leg[max(0, i - 1)], leg[min(len(leg) - 1, i + 1)]
            n = math.hypot(b[0] - a[0], b[2] - a[2]) or 1
            ux, uz = (b[0] - a[0]) / n, (b[2] - a[2]) / n
            rows.append([round(v, 1) for v in (x, y, z, track.room(x, y, z, uz, -ux), track.room(x, y, z, -uz, ux))])
        out.append(rows)
    return out, "steps to %s m" % ", ".join("%g" % u for u in steps)


def main(argv):
    game = conf.find_dir("rp4", "game")
    if argv[:1] == ["-g"]:
        game, argv = argv[1], argv[2:]
    arc = Archive(os.path.join(game, "RPL4.RES"))
    for key in argv or [k for k, _ in rp4.MAPS]:
        track = Track(arc, key)
        legs, how = lines(track)
        if not legs:
            print("%-8s no way round found" % key, flush=True)
            continue
        os.makedirs(OUT, exist_ok=True)
        with open(os.path.join(OUT, key + ".json"), "w", encoding="ascii", newline="\n") as f:
            f.write('{"doors": %s,\n"legs": [\n' % json.dumps(track.doors) + ",\n".join(json.dumps(g, separators=(",", ":")) for g in legs) + "\n]}\n")
        print("%-8s %s m, %s" % (key, " ".join("%d" % (len(g) * EVERY) for g in legs), how), flush=True)


if __name__ == "__main__":
    main(sys.argv[1:])
