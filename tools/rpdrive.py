#!/usr/bin/env python3
"""How Red Planet's CPU racers drive: the real track, a line round it, and a
driver that follows it.

THE TRACK. red_planet_68020_res holds what the game itself collides a racer
with, keyed as the models are: kind 0 the solids - x, y and height, each min
and max, and a type: 12 a box, 13 a cylinder, 0-3 a ramp (rising to -y, +x,
+y, -x), 4-7 a corner prism - and kind 1 the spaces a racer may be in: out of
every one of them it is wrecked. A scenario's class 3 lines place them. A
model with neither is as solid as the box it is drawn in (its header, in
red_planet_ti_res): the bars, blocks and posts of a track. Some have spaces round them
and no solid, and are as solid as they are drawn: slabs and raised decks, and
the ramps up to them (DECKS, RAMPS). (Of every place
racers were recorded in, none is in a solid or out of the spaces.)

THE RACER, measured on an empty floor in the mode people drive in (button 30,
"standard"; the CPU racers used to drive in the pedal mode, which tops out at
45 m/s and slides sideways through every turn):
  - thrust 14.9 m/s2 at full throttle, drag 0.158 of its speed a second: a
    top speed of some 94 m/s, 50 five seconds from standing;
  - the stick turns that thrust: a steady 13.5 m/s2 sideways at full stick, at
    any speed, with no slide - and nothing left to push with meanwhile;
  - reverse (button A8, a toggle) with the throttle open is the brake: the
    same thrust the other way. Letting off alone is slow: 40 to 34 in a second;
  - the pedals (A1, A2) spin it 60 degrees a second whatever its speed, and
    it slides: for turning round;
  - it is fastest hugging the ground; the stick pulled right back (A3) lifts
    it from 2 m to 12 in two seconds and to about 20 in four.

usage: rpdrive.py <Game Files> <scenario> [--png FILE]   the track and the line
       rpdrive.py <Game Files> --lines FOLDER            every track's lines worked
         out and kept there (the hub's: redplanet\\lines), so no race waits for them
"""
import heapq
import math
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import model  # noqa: E402

CELL = 5.0
ROOM = 5.0          # headroom a racer needs
CLIMB = 20.5        # the highest step it can hop up
LIP = 2.6           # a rise in one cell above this is a wall to steer by, or a climb
THRUST, DRAG, SIDE = 14.9, 0.158, 13.5
RAMPS = (139, 140)          # 16 m wide and 100 long, rising 10 and 20 m to -y
DECKS = (134, 135, 136, 514)
# What each craft can do (Vehicle_List order, all 22 measured): the sideways
# pull of a full stick, m/s2, and how many metres it is up after .5, 1, 1.5,
# 2, 2.5, 3, 4 and 5 seconds of a full pull from the ground - the heavier,
# the higher, and the wider it turns.
GRIP = [14.3, 14.3, 10.5, 11.5, 11.5, 9.1, 7.9, 13.1, 12.7, 13.0, 12.5, 11.9, 11.0, 10.8, 10.9, 7.8, 6.7, 6.5, 8.0,
        13.7, 9.8, 12.9]
TIMES = (0.0, 0.5, 1.0, 1.5, 2.0, 2.5, 3.0, 4.0, 5.0)
LIGHT, MIDDLE = (0, 1.5, 4.1, 6.8, 9.2, 11.2, 12.7, 14.7, 15.4), (0, 1.9, 5.3, 8.7, 11.7, 14.1, 16.0, 18.4, 19.5)
HEAVY, HEAVIER = (0, 2.5, 7.0, 11.8, 16.0, 19.5, 22.4, 26.3, 28.3), (0, 2.8, 7.9, 13.2, 17.8, 21.5, 24.4, 28.2, 29.5)
RISE = [LIGHT] * 2 + [MIDDLE] * 3 + [HEAVY] * 2 + [LIGHT] * 4 + [MIDDLE] * 4 + [HEAVIER] * 4 + [LIGHT, HEAVIER, LIGHT]
LOW, HIGH = 13.0, 21.0  # the steps every craft can jump, and the strong ones
NEAR = [(1, 0, 1.0), (-1, 0, 1.0), (0, 1, 1.0), (0, -1, 1.0),
        (1, 1, 1.414), (1, -1, 1.414), (-1, 1, 1.414), (-1, -1, 1.414)]


def turn_to(a, b):
    """From heading a to b, -180 to 180."""
    return (b - a + 540.0) % 360.0 - 180.0


def bearing(dx, dy):
    return math.degrees(math.atan2(dx, -dy)) % 360.0


def shapes(path):
    b = open(path, "rb").read()
    n, = struct.unpack_from(">I", b)
    kinds = {}
    for i in range(n):
        k, o = struct.unpack_from(">II", b, 4 + 8 * i)
        c, = struct.unpack_from(">I", b, o)
        d = kinds[k] = {}
        if k not in (0, 1):
            continue
        for j in range(c):
            sid, _size, at, _ = struct.unpack_from(">4I", b, o + 4 + 16 * j)
            m, = struct.unpack_from(">I", b, at)
            d[sid] = [struct.unpack_from(">6fH", b, at + 4 + 26 * e) for e in range(m)]
    return kinds


class Track:
    def __init__(self, game_files, scenario):
        res = os.path.join(game_files, "Cockpit Software")
        name = next(n for n in os.listdir(res) if n.lower().endswith("_68020_res"))
        kinds = shapes(os.path.join(res, name))
        solids, spaces = kinds.get(0, {}), kinds.get(1, {})
        name = next(n for n in os.listdir(res) if n.lower().endswith("_ti_res"))
        drawn = model.archive(open(os.path.join(res, name), "rb").read())
        self.name = scenario
        with open(os.path.join(game_files, "Scenarios", scenario), "rb") as f:
            self.source = f.read()
        text = self.source.decode("mac-roman", "replace")
        rows = [l.split() for l in text.replace("\r", "\n").split("\n")]
        self.jump = LOW                 # the highest step to jump: higher ones by the wall beside them
        self.caution = {}               # {(x, y) // 10: share of full speed} (rplearn.py)
        self.drops = [tuple(float(v) for v in f[:4]) for f in rows if len(f) == 5 and f[4] == "-1" and f[0] != "-1"]
        self.zones = [(float(f[2]), float(f[3]), float(f[-1]) if float(f[-1]) > 0 else 300.0)
                      for f in rows if len(f) >= 4 and f[0] == "15"]
        self.doors = [(float(f[2]), float(f[3]), float(f[5])) for f in rows if len(f) >= 7 and f[0] == "14"]
        self.space, self.solid, decks, boxes = {}, {}, {}, []
        self.steep, self.used, self.pinch = set(), set(), set()
        self.slope = {}                 # cells of a slanted wall
        self.exact = {}                 # {cell: the solids in or by it, as they are}
        placed = [(59, x, y, 0.0, h, 1.0) for x, y, h in self.doors]
        for f in rows:
            if len(f) >= 8 and f[0] == "3":
                try:
                    placed.append((int(f[1]),) + tuple(float(v) for v in f[2:7]))
                except ValueError:
                    pass
        for sid, x, y, z, h, s in placed:
            if sid not in solids and sid not in spaces and len(drawn.get(sid) or b"") >= 64:
                x0, x1, h0, h1, z0, z1 = [model.f32(v) for v in struct.unpack_from(">6I", drawn[sid], 36)]
                self.put(self.solid, x, y, z, h, s or 1.0, (x0, x1, -z1, -z0, h0, h1, 12), True, 4.0)
                self.keep(x, y, z, h, s or 1.0, (x0, x1, -z1, -z0, h0, h1, 12))
            elif sid in DECKS + RAMPS and sid not in solids and len(drawn.get(sid) or b"") >= 64:
                x0, x1, h0, h1, z0, z1 = [model.f32(v) for v in struct.unpack_from(">6I", drawn[sid], 36)]
                for to in (self.solid, decks) if x1 - x0 < 20.0 else (self.solid,):
                    self.put(to, x, y, z, h, s or 1.0, (x0, x1, -z1, -z0, h0, h1, 0 if sid in RAMPS else 12), True)
            for e in spaces.get(sid, ()):
                a = math.radians(h)
                pts = [(x + (u * math.cos(a) - v * math.sin(a)) * (s or 1.0), y + (u * math.sin(a) + v * math.cos(a)) * (s or 1.0))
                       for u in e[:2] for v in e[2:4]]
                boxes.append((min(p[0] for p in pts), max(p[0] for p in pts), min(p[1] for p in pts), max(p[1] for p in pts),
                              z + e[4] * (s or 1.0), z + e[5] * (s or 1.0)))
                self.put(self.space, x, y, z, h, s or 1.0, e, False)
            for e in solids.get(sid, ()):
                self.put(self.solid, x, y, z, h, s or 1.0, e, True)
                self.keep(x, y, z, h, s or 1.0, e)
                wide = e[3] - e[2] if e[6] in (0, 2) else e[1] - e[0]
                if e[6] in (0, 1, 2, 3) and (e[5] - e[4]) * CELL > LIP * wide:
                    self.put(self.slope, x, y, z, h, s or 1.0, e, True)
        # The doors' leaves, open (hub.py: read from a pod's memory): the way
        # through is some fifty metres, not quite in the middle.
        for x, y, h in self.doors:
            flip = abs(h - 180.0) < 1.0
            for x0, x1 in ((22.5, 90.0), (-90.0, -29.0)) if flip else ((-90.0, -22.5), (29.0, 90.0)):
                self.put(self.solid, x, y, 0.0, 0.0, 1.0,
                         (x0, x1, -15.0 if flip else 0.0, 0.0 if flip else 15.0, 0.0, 60.0, 12), True)
        self.deck = decks               # (a way with nothing at its sides)
        # Where two pieces do not quite meet, high up: out of every space, and
        # a racer that crosses that slowly is wrecked. (One track has some.)
        self.cracks = [(max(a[0], b[0]), min(a[1], b[1]), a[3], b[2]) for a in boxes for b in boxes
                       if 0.3 < b[2] - a[3] < 3.0 and min(a[1], b[1]) - max(a[0], b[0]) > 20.0 and min(a[5], b[5]) - max(a[4], b[4]) > 4.0
                       and max(a[4], b[4]) > 5.0
                       and not any(c[2] <= a[3] and c[3] >= b[2] and c[0] < min(a[1], b[1]) and c[1] > max(a[0], b[0])
                                   and c[4] < min(a[5], b[5]) - 1.0 and c[5] > max(a[4], b[4]) + 1.0 for c in boxes)]
        self._floor = {}
        self.clear = {}
        self.z = {}
        self.flood()

    def keep(self, x, y, z, h, s, e):
        """A solid, by the cells it is in or within one of: (x, y, cos, sin,
        its box)."""
        x0, x1, y0, y1, z0, z1 = [v * s for v in e[:6]]
        a = math.radians(h)
        ca, sa = math.cos(a), math.sin(a)
        pts = [(x + u * ca - v * sa, y + u * sa + v * ca) for u in (x0, x1) for v in (y0, y1)]
        it = x, y, ca, sa, x0, x1, y0, y1, z + z0, z + z1, e[6]
        for cx in range(int(min(p[0] for p in pts) // CELL), int(max(p[0] for p in pts) // CELL) + 1):
            for cy in range(int(min(p[1] for p in pts) // CELL), int(max(p[1] for p in pts) // CELL) + 1):
                self.exact.setdefault((cx, cy), []).append(it)

    def hits(self, px, py, z):
        """Whether a racer riding on a floor at z would touch a solid there -
        by the solids themselves, not their cells. (Ramps: by their boxes'
        top halves.)"""
        for x, y, ca, sa, x0, x1, y0, y1, lo, hi, kind in self.exact.get(self.cell(px, py), ()):
            if lo < z + ROOM - 0.5 and hi > z + LIP and kind > 3:
                dx, dy = px - x, py - y
                if x0 <= dx * ca + dy * sa <= x1 and y0 <= -dx * sa + dy * ca <= y1:
                    return True
        return False

    def room_beside(self, x, y, z, ux, uy, most=9.0):
        """How far it is to the first solid on the left and on the right of a
        place, going the way of the unit vector (ux, uy) - looked at a racer's
        length ahead and behind, too."""
        out = []
        for nx, ny in ((uy, -ux), (-uy, ux)):
            far = most
            for along in (-12.0, -5.0, 0.0, 5.0, 12.0):
                at = 0.0
                while at < far and not self.hits(x + ux * along + nx * at, y + uy * along + ny * at, z):
                    at += 0.5
                far = min(far, at)
            out.append(far)
        return out

    @staticmethod
    def put(to, x, y, z, h, s, e, solid, wide=0.01):
        x0, x1, y0, y1, z0, z1 = [v * s for v in e[:6]]
        kind = e[6]
        a = math.radians(h)
        ca, sa = math.cos(a), math.sin(a)
        pts = [(x + u * ca - v * sa, y + u * sa + v * ca) for u in (x0, x1) for v in (y0, y1)]
        # (a thing thinner than a cell takes the cells it touches)
        mx = max(wide, CELL / 2 - 0.01) if solid and x1 - x0 < CELL else wide
        my = max(wide, CELL / 2 - 0.01) if solid and y1 - y0 < CELL else wide
        for cx in range(int(min(p[0] for p in pts) // CELL), int((max(p[0] for p in pts) - 0.01) // CELL) + 1):
            for cy in range(int(min(p[1] for p in pts) // CELL), int((max(p[1] for p in pts) - 0.01) // CELL) + 1):
                dx, dy = (cx + 0.5) * CELL - x, (cy + 0.5) * CELL - y
                u, v = dx * ca + dy * sa, -dx * sa + dy * ca
                if not (x0 - mx <= u <= x1 + mx and y0 - my <= v <= y1 + my):
                    continue
                lo, hi = z + z0, z + z1
                if solid:
                    fu = min(1.0, max(0.0, (u - x0) / max(0.01, x1 - x0)))
                    fv = min(1.0, max(0.0, (v - y0) / max(0.01, y1 - y0)))
                    if kind == 0:
                        hi = lo + (hi - lo) * (1 - fv)
                    elif kind == 1:
                        hi = lo + (hi - lo) * fu
                    elif kind == 2:
                        hi = lo + (hi - lo) * fv
                    elif kind == 3:
                        hi = lo + (hi - lo) * (1 - fu)
                    elif (kind == 4 and fu <= fv or kind == 5 and fu + fv <= 1
                          or kind == 6 and fv <= fu or kind == 7 and fu + fv >= 1
                          or kind == 13 and (2 * fu - 1) ** 2 + (2 * fv - 1) ** 2 > 1):
                        continue
                to.setdefault((cx, cy), []).append((lo, hi))

    @staticmethod
    def cell(x, y):
        return int(x // CELL), int(y // CELL)

    def floor(self, c, z, over=False):
        """The floor a racer at height z would ride on in cell c, or None:
        the highest at or under it, else the lowest it could hop up to. over:
        z may be over the roof it was dropped through."""
        key = (c, z, over)
        if key in self._floor:
            return self._floor[key]
        best = None
        spaces = self.space.get(c)
        if spaces:
            solid = self.solid.get(c, ())
            for f in [0.0] + [hi for _, hi in solid] + [lo for lo, _ in spaces if lo > 0]:
                if f < 0 or f > z + CLIMB or any(hi > f + 0.1 and lo < f + ROOM for lo, hi in solid):
                    continue
                if not any(lo <= f + 2.5 <= hi for lo, hi in spaces):
                    continue
                if not over and f < z - 1.0 and any(hi > f + 0.1 and lo < z - 0.1 for lo, hi in solid):
                    continue        # (a deck between)
                k = (0, z - f) if f <= z + 1.5 else (1, f)
                if best is None or k < best[0]:
                    best = (k, f)
            best = best and best[1]
        self._floor[key] = best
        return best

    def ceiling(self, c, f):
        """The lowest thing over a racer riding on floor f."""
        top = [lo for lo, hi in self.solid.get(c, ()) if lo >= f + ROOM - 0.1]
        top += [max([hi for lo, hi in self.space.get(c, ()) if lo <= f + 2.5 <= hi] or [f + 60.0])]
        return min(top)

    def flood(self):
        """Everywhere a racer can get to from the start line, its floor
        there, and how far each cell is from a wall."""
        q = []
        for _, x, y, z in self.drops:
            c = self.cell(x, y)
            f = self.floor(c, z)
            f = self.floor(c, z, True) if f is None else f
            if f is not None and c not in self.z:
                self.z[c] = f
                q.append(c)
        while q:
            n = []
            for c in q:
                for dx, dy, _ in NEAR[:4]:
                    d = (c[0] + dx, c[1] + dy)
                    if d not in self.z:
                        f = self.floor(d, self.z[c])
                        if f is not None:
                            self.z[d] = f
                            n.append(d)
            q = n
        # Pits: a space whose bottom is off the ground with nothing under it.
        # Sinking out of one is a wreck. (A start line hung over nothing is
        # none: racers are dropped there.)
        self.pit = set()
        left = {c for c, f in self.z.items() if f > 0.1 and not any(abs(hi - f) < 0.6 for _, hi in self.solid.get(c, ()))}
        starts = {self.cell(x, y) for _, x, y, _ in self.drops}
        while left:
            q = [left.pop()]
            for c in q:
                for dx, dy, _ in NEAR:
                    d = (c[0] + dx, c[1] + dy)
                    if d in left:
                        left.remove(d)
                        q.append(d)
            if not starts.intersection(q):
                self.pit.update(q)
        heap = []
        for c, z in self.z.items():
            for dx, dy, _ in NEAR[:4]:
                f = self.z.get((c[0] + dx, c[1] + dy))
                if f is None or f > z + LIP or (c[0] + dx, c[1] + dy) in self.pit or c in self.deck and f < z - LIP:
                    self.clear[c] = CELL / 2
                    heap.append((CELL / 2, c))
                    break
        heapq.heapify(heap)
        while heap:
            d, c = heapq.heappop(heap)
            if d > self.clear[c] or d > 60.0:
                continue
            for dx, dy, far in NEAR:
                n = (c[0] + dx, c[1] + dy)
                if n in self.z and d + far * CELL < self.clear.get(n, 1e9):
                    self.clear[n] = d + far * CELL
                    heapq.heappush(heap, (d + far * CELL, n))
        # A narrow way past something low: over that, sooner.
        def beside(c, dx, dy):          # (how much higher it is there: 99 = a wall)
            return max(self.z.get((c[0] + dx * k, c[1] + dy * k), 1e3) - self.z[c] for k in (1, 2))
        self.squeeze = {c for c, d in self.clear.items() if d <= CELL and any(
            LIP < beside(c, dx, dy) <= 10.5 and beside(c, -dx, -dy) > LIP for dx, dy, _ in NEAR[:4])}

    def first_zone(self):
        """The scoring zone ahead of the first place racers are dropped at."""
        if not self.zones or not self.drops:
            return 0
        h, x, y = self.drops[0][:3]
        return min(range(len(self.zones)), key=lambda k: abs(turn_to(h, bearing(self.zones[k][0] - x, self.zones[k][1] - y))))

    def path(self, x, y, z, goal, radius):
        """search() keeping to the ground, which is quick; and round each step
        in that too high to jump, or if there is no such way, in the air."""
        def long_enough(p, up):           # (the way to get up off the ground in, before a high step)
            k = next((k for k, a in enumerate(pts) if a is p), None) if pts else None
            if k is None:
                return True
            m = k
            while m > 0 and abs(pts[m - 1][2] - p[2]) < 4.0 and self.ceiling(self.cell(*pts[m - 1][:2]), pts[m - 1][2]) > p[2] + 25.0:
                m -= 1
            run = sum(math.dist(a[:2], b[:2]) for a, b in zip(pts[m:k], pts[m + 1:k + 1]))
            # (or no more than a gap, from one height across to the same)
            return run > 75.0 or m == 0 or run < 45.0 and pts[m - 1][2] > up - LIP

        def bad(p, q):
            c, rise = self.cell(*q[:2]), q[2] - p[2]
            if c in self.slope:
                return False
            if rise > LOW and not long_enough(p, q[2]):
                return True
            return rise > self.jump or (self.cell(*p[:2]) in self.slope and rise >= (-8.0 if self.shelf(c, q[2]) else 0.5))
        def in_the_air():               # (and not by a jump there is no run-up for)
            nonlocal pts
            for _ in range(5):
                pts = self.search(x, y, z, goal, radius, True)
                short = [q for p, q in zip(pts, pts[1:]) if bad(p, q) and LOW < q[2] - p[2] <= self.jump] if pts else ()
                if not short:
                    break
                for q in short:
                    c = self.cell(*q[:2])
                    self.steep.update((c[0] + i, c[1] + j) for i in range(-10, 11) for j in range(-10, 11))
            return pts
        self.steep = set()
        pts = self.search(x, y, z, goal, radius)
        if not pts:
            return in_the_air()
        i = 1
        while pts and i < len(pts):
            if bad(pts[i - 1], pts[i]):
                a, b = max(0, i - 130), min(len(pts) - 1, i + 16)
                jump, self.jump = self.jump, LOW        # (by a wall, if there is one)
                way = self.search(*pts[a], pts[b][:2], 12.0, True, 2500.0)
                self.jump = jump
                if not way or abs(way[-1][2] - pts[b][2]) >= LIP or any(bad(p, q) for p, q in zip(way, way[1:])):
                    before = pts
                    return in_the_air() or before
                pts[a:b + 1] = way
                i = a + len(way) - 1
            i += 1
        return pts

    def search(self, x, y, z, goal, radius, air=False, most=1e18):
        """The cells from a place to within radius of goal, keeping off the
        walls and off steps where there is a way round: [(x, y, height)] or
        None."""
        start = self.cell(x, y)
        f = self.floor(start, z + 1.0)
        if f is None or start not in self.z:
            near = [c for c in ((start[0] + i, start[1] + j) for i in range(-4, 5) for j in range(-4, 5)) if c in self.z]
            if not near:
                return None
            start = min(near, key=lambda c: (c[0] - start[0]) ** 2 + (c[1] - start[1]) ** 2)
            f = self.z[start]
        # (cell, height, whether that is in the air): there being hardly any
        # gravity, a racer that has ridden up a slanted wall keeps that height,
        # less some three metres a second - the way on to a ledge too high to
        # jump. Heights within 2.5 m of each other count as one.
        s0 = (start, int(f / (2.5 if air else 9.0)), False)
        cost, back, high, heap, shut = {s0: 0.0}, {s0: None}, {s0: f}, [(0.0, s0)], set()
        cells = goal if isinstance(goal, dict) else None        # ({cell: height} to get to any of)
        gx, gy = (0.0, 0.0) if cells else (goal[0] / CELL - 0.5, goal[1] / CELL - 0.5)
        while heap:
            d, s = heapq.heappop(heap)
            if s in shut:
                continue
            if d > most + 400.0:
                return None
            shut.add(s)
            d = cost[s]
            c, _, up = s
            z = high[s]
            if (c in cells and abs(cells[c] - z) < LIP) if cells else math.hypot((c[0] + 0.5) * CELL - goal[0], (c[1] + 0.5) * CELL - goal[1]) < radius:
                out = []
                while s:
                    out.append(((s[0][0] + 0.5) * CELL, (s[0][1] + 0.5) * CELL, high[s]))
                    s = back[s]
                return out[::-1]
            sloping = c in self.slope
            dear = 120.0 if self.jump <= LOW else 400.0     # (ten seconds; what it can jump is quicker)
            for dx, dy, far in NEAR:
                n = (c[0] + dx, c[1] + dy)
                f = self.floor(n, z)
                if f is None or (dx and dy and (self.floor((c[0] + dx, c[1]), z) is None
                                                or self.floor((c[0], c[1] + dy), z) is None)):
                    continue
                near = 1.0 - self.clear.get(n, 0.0) / 25.0
                rise = f - z
                if LOW < rise <= self.jump and n in self.steep and n not in self.slope and not up and not sloping:
                    continue            # (no way to get up off the ground in, before it)
                if rise > LIP and self.ceiling(c, z) < f + ROOM:
                    continue            # (up through the deck it is under)
                step = far * (1.0 + (12.0 * near * near if near > 0 else 0.0) + (15.0 if n in self.squeeze else 0.0) + (60.0 if n in self.pinch else 0.0) + (1.0 if n in self.used else 0.0) + (40.0 if n in self.pit else 0.0))
                if n in self.slope and rise < 12.0:
                    to = [(step + 6.0 * max(0.0, rise), f, False)]
                elif up or sloping:     # (on to a ledge from above it, not at its edge)
                    # (dearer than a step of 10 m, which is jumped)
                    to = [(step + (dear if sloping and rise < -LIP else 0.0), f, False)] if rise < (-8.0 if sloping and self.shelf(n, f) else 0.5) else (
                        [] if air or rise > 25.0 else [(step + 600.0 + 6.0 * rise * abs(rise), f, False)])
                elif rise <= 5.0:
                    to = [(step + (0.0 if rise < 1.5 else rise * 5), f, False)]
                else:
                    to = [(step + (1.0 if rise < self.jump else 6.0) * rise * rise, f, False)]
                # Up on to a deck that has a way under it, too.
                if not up and not sloping and n not in self.steep and any(LIP < hi - z <= self.jump for _, hi in self.solid.get(n, ())):
                    g = self.floor(n, z + self.jump)
                    if g is not None and g > max(f, z) + LIP and n not in self.slope and self.ceiling(c, z) >= g + ROOM and not (
                            dx and dy):
                        to.append((step + (g - z) ** 2, g, False))
                if air and rise < -LIP:         # (off a slanted wall, or a ledge)
                    h = round(2.0 * z - 0.7 * far) / 2.0
                    if h > f + LIP and self.open(n, h):
                        to.append((step + (0.6 * far if self.jump <= LOW else 1.6 * far + (dear if sloping else 0.0)), h, True))
                for nd, h, u in to:
                    t = n, int(h / (2.5 if air else 9.0)), u
                    if d + nd < cost.get(t, 1e18):
                        cost[t], back[t], high[t] = d + nd, s, h
                        heapq.heappush(heap, (d + nd + (0.0 if cells else 0.99 * math.hypot(n[0] - gx, n[1] - gy)), t))
        return None

    def shelf(self, c, f):
        """Whether the floor f at c is a ledge beside a slanted wall that
        comes from below it: to be come on to from well above."""
        for dx, dy, _ in NEAR:
            n = (c[0] + dx, c[1] + dy)
            if n in self.slope and self.z.get(n, f) < f - LIP:
                return True
        return False

    def gap(self, c, z):
        """How far cell c is from a wall, or off the edge of a deck, for a
        racer on a floor at z there (clear is for the first floor found)."""
        if abs(self.z.get(c, 1e9) - z) < LIP:
            return self.clear.get(c, CELL / 2)
        for k in range(1, 4):
            for i in range(-k, k + 1):
                for j in (range(-k, k + 1) if abs(i) == k else (-k, k)):
                    f = self.floor((c[0] + i, c[1] + j), z)
                    if f is None or abs(f - z) > LIP:
                        return (k - 0.5) * CELL
        return 3.5 * CELL

    def open(self, c, h):
        """Whether there is room for a racer in the air there."""
        return (not any(hi > h + 0.1 and lo < h + ROOM for lo, hi in self.solid.get(c, ()))
                and any(lo <= h + 2.5 <= hi for lo, hi in self.space.get(c, ())))

    def sees(self, x, y, z, tx, ty):
        """Whether the straight way there is open and near enough level."""
        n = int(math.hypot(tx - x, ty - y) / (CELL * 0.8)) + 1
        f = self.floor(self.cell(x, y), z)
        if f is None:
            return False
        for i in range(1, n + 1):
            g = self.floor(self.cell(x + (tx - x) * i / n, y + (ty - y) * i / n), f)
            if g is None or g > f + LIP:
                return False
            f = g
        return True


class Line:
    """A line to race: points some STEP metres apart with their floor, the
    room over them, and how fast each may be taken."""
    STEP = 8.0
    KEEPS = "p", "fly", "floor", "roof", "room", "slope", "climbs", "rides", "cusp"

    def __init__(self, track, pts, z):
        self.track = track
        self.p = self.resample([q[:2] for q in pts])
        self.fly, k = [], 0             # the height it is kept at
        for q in self.p:
            k = min(range(k, min(len(pts), k + 8)), key=lambda i: math.dist(pts[i][:2], q))
            self.fly.append(pts[k][2])
        hops = [q for o, q in zip(pts, pts[1:]) if q[2] - o[2] > LIP and track.cell(*q[:2]) not in track.slope
                and track.cell(*o[:2]) not in track.slope]
        self.p = self.smooth(self.p)
        wall = [track.cell(*q) in track.slope or h > (track.floor(track.cell(*q), h) or 0.0) + LIP for q, h in zip(self.p, self.fly)]
        # Through the middle of a door's gap, which is 3 m to one side of it.
        for x, y, h in track.doors:
            mid = x + (-3.0 if abs(h - 180.0) < 1.0 else 3.0)
            for i, q in enumerate(self.p):
                k = min(1.0, max(0.0, (90.0 - abs(q[1] - y)) / 60.0))
                if k and abs(q[0] - x) < 60.0 and not wall[i]:
                    self.p[i] = (q[0] + (mid - q[0]) * k, q[1])
        self.centre(wall)
        n = len(self.p)
        self.floor, self.roof, self.room = [], [], []
        f = track.floor(track.cell(*self.p[0]), z)
        f = track.floor(track.cell(*self.p[0]), z, True) if f is None else f
        f = z if f is None else f
        for q in self.p:
            c = track.cell(*q)
            g = track.floor(c, max(f, self.fly[len(self.floor)]))
            f = f if g is None else g
            self.floor.append(f)
            self.roof.append(track.ceiling(c, f) if track.space.get(c) else f + 60.0)
            self.room.append(track.gap(c, f))
        self.slope = [track.cell(*q) in track.slope for q in self.p]
        # The steps to jump: where it goes up one, by the path's own.
        self.climbs, at = [], 1
        for x, y, h in hops:
            near = min(range(at, max(at + 1, n)), key=lambda i: math.dist(self.p[i], (x, y)) if i < n else 1e9)
            for i in range(max(1, near - 3), min(n, near + 4)):
                if self.floor[i] - self.floor[i - 1] > LIP and i not in self.climbs:
                    self.climbs.append(i)
                    at = i
                    break
        self.fly = [h if h > f + LIP and not up else None for h, f, up in zip(self.fly, self.floor, self.slope)]
        # The ways up by a slanted wall: (where it begins, where it comes
        # down on the ledge, the top of the wall it needs).
        self.rides, i = [], 1
        while i < n:
            j = i
            while j < n - 1 and (self.fly[j] is not None or self.slope[j]):
                j += 1
            if j > i and any(self.slope[i:j]) and self.floor[j] > self.floor[i - 1] + LIP:
                self.rides.append((i, j, max(range(i, j), key=lambda k: self.floor[k] if self.slope[k] else -1.0)))
            i = max(i + 1, j)
        self.cusp = False
        self.speeds = {}

    def v(self, grip):
        """How fast each point may be taken by a craft with that grip."""
        if grip not in self.speeds:
            self.speeds[grip] = self.profile(float(os.environ.get("RP_C", "1.0")) * grip, float(os.environ.get("RP_B", "10")))
        return self.speeds[grip]

    def profile(self, corner, brake=8.0, top=95.0):
        n = len(self.p)
        out = []
        for i in range(n):
            v = top
            for w in (2, 4):
                a, b, c = self.p[max(0, i - w)], self.p[i], self.p[min(n - 1, i + w)]
                d1, d2 = math.dist(a, b), math.dist(b, c)
                if d1 > 1 and d2 > 1:
                    t = math.radians(abs(turn_to(bearing(b[0] - a[0], b[1] - a[1]), bearing(c[0] - b[0], c[1] - b[1]))))
                    k = 2 * math.sin(min(t, 1.57) / 2) / ((d1 + d2) / 2)
                    if k > 1e-4:
                        v = min(v, math.sqrt(corner / k))
            v = min(v, float(os.environ.get("RP_R", "30")) + 5.0 * self.room[i])       # a narrow way: 30 m/s with a wall at its side, flat out from 15 m off
            if self.room[i] < 3.0:
                v = min(v, 24.0)                        # (4 m to spare is a scrape)
            v *= self.track.caution.get((int(b[0] // 10), int(b[1] // 10)), 1.0)     # (where racers keep getting hurt)
            out.append(max(14.0, v))
        for i in self.climbs:
            up = self.floor[i] - self.floor[i - 1]
            # (slow enough by where it must pull, not from there on: the brake
            # is the thrust that lifts it, turned round)
            for j in range(max(0, i - (6 if up < 12 else 14)), min(n, i + 2)):
                out[j] = min(out[j], 50.0 if up < 6 else 40.0 if up < 12 else 29.0)
        # Down off a ledge and under something low: time enough to sink.
        for i in range(1, n):
            low = self.roof[i] - 4.5
            j = i
            while j > 0 and self.floor[j - 1] <= low and i - j < 40:
                j -= 1
            if j and i - j < 40:
                t = 1.0 + max(0.0, self.floor[j - 1] + 3.0 - low) / 6.5
                for k in range(max(0, j - 1), i + 1):
                    out[k] = min(out[k], max(14.0, (i - j + 1) * self.STEP / t))
        if self.cusp:
            out[-1] = min(out[-1], 20.0)
        # Every point slow enough to be braked for the ones after it.
        for i in range(n - 2, -1, -1):
            d = math.dist(self.p[i], self.p[i + 1])
            out[i] = min(out[i], math.sqrt(out[i + 1] ** 2 + 2 * (brake + DRAG * out[i + 1]) * d))
        return out

    @classmethod
    def resample(cls, pts):
        out, left = [pts[0]], cls.STEP
        for a, b in zip(pts, pts[1:]):
            d = math.dist(a, b)
            at = left
            while at <= d:
                out.append((a[0] + (b[0] - a[0]) * at / d, a[1] + (b[1] - a[1]) * at / d))
                at += cls.STEP
            left = at - d
        if math.dist(out[-1], pts[-1]) > 1.0:
            out.append(pts[-1])
        return out

    def smooth(self, p):
        """The path's corners opened out as wide as its walls allow: each
        point drawn to where its neighbours, near and far, say a gentle curve
        would have it - unless that is nearer a wall than it may go."""
        tr = self.track
        p = list(p)
        n = len(p)
        z = [tr.floor(tr.cell(*q), h) for q, h in zip(p, self.fly)]
        may = [min(11.0, tr.gap(tr.cell(*q), f)) if f is not None else 2.5 for q, f in zip(p, z)]
        held = [tr.cell(*q) in tr.slope for q in p]
        air = [h > (f or 0.0) + LIP and not up for h, f, up in zip(self.fly, z, held)]
        for w, times in ((8, 30), (4, 60), (2, 60), (1, 30)):
            for _ in range(times):
                for i in range(1, n - 1):
                    k = min(w, i, n - 1 - i)
                    a, b, me = p[i - k], p[i + k], p[i]
                    if k * 2 <= min(i, n - 1 - i):       # (least bending, where there is line enough)
                        a2, b2 = p[i - 2 * k], p[i + 2 * k]
                        tx = (4 * (a[0] + b[0]) - a2[0] - b2[0]) / 6
                        ty = (4 * (a[1] + b[1]) - a2[1] - b2[1]) / 6
                    else:
                        tx, ty = (a[0] + b[0]) / 2, (a[1] + b[1]) / 2
                    q = (me[0] + 0.5 * (tx - me[0]), me[1] + 0.5 * (ty - me[1]))
                    c = tr.cell(*q)
                    if held[i] or z[i] is None:
                        continue
                    if air[i]:
                        if all(tr.open((c[0] + dx, c[1] + dy), self.fly[i]) for dx, dy in ((0, 0), (1, 0), (-1, 0), (0, 1), (0, -1))):
                            p[i] = q
                        continue
                    f = tr.floor(c, z[i] + 0.5)
                    if f is not None and abs(f - z[i]) < 1.0 and tr.gap(c, f) >= may[i]:
                        p[i] = q
        # Off the walls it still scrapes - to the middle of a way too narrow
        # for that - and the kinks that makes smoothed out.
        for _ in range(25):
            q = list(p)
            for i in range(1, n - 1):
                if z[i] is None or air[i] or any(held[max(0, i - 2):i + 3]):
                    continue
                px, py = self.shove(p[i], z[i])
                q[i] = (p[i][0] + px, p[i][1] + py)
            for i in range(1, n - 1):
                if any(held[i - 1:i + 2]):
                    continue
                p[i] = ((q[i - 1][0] + 4 * q[i][0] + q[i + 1][0]) / 6, (q[i - 1][1] + 4 * q[i][1] + q[i + 1][1]) / 6)
        return p

    def centre(self, wall):
        """Between the solids as they are, not as their cells: in the middle
        of a narrow way - some are 10 m, a racer 6 or 7 - and so before it and
        after it that it goes in straight."""
        tr, n, tight = self.track, len(self.p), set()
        for _ in range(3):
            for i in range(1, n - 1):
                if wall[i]:
                    continue
                k = min(3, i, n - 1 - i)        # (the way it goes, not each wiggle)
                (x, y), a, b = self.p[i], self.p[i - k], self.p[i + k]
                d = math.dist(a, b) or 1.0
                ux, uy = (b[0] - a[0]) / d, (b[1] - a[1]) / d
                f = tr.floor(tr.cell(x, y), self.fly[min(i, len(self.fly) - 1)])
                if f is None or tr.hits(x, y, f):
                    continue
                left, right = tr.room_beside(x, y, f, ux, uy)
                keep = min(7.0, (left + right) / 2)
                if left + right < 13.0:
                    tight.add(i)
                off = max(0.0, keep - left) - max(0.0, keep - right)        # (to the right)
                if abs(off) > 0.2:
                    self.p[i] = x - uy * off, y + ux * off
            for i in range(1, n - 1):
                if i not in tight and not any(wall[i - 1:i + 2]):
                    a, q, b = self.p[i - 1:i + 2]
                    self.p[i] = (a[0] + 2 * q[0] + b[0]) / 4, (a[1] + 2 * q[1] + b[1]) / 4

    def shove(self, at, z, keep=8.0):
        """How far to move to be keep metres from what is solid beside it."""
        tr = self.track
        cx, cy = tr.cell(*at)
        up = (cx, cy) in tr.deck and z > 3.0
        l = r = u = d = 0.0
        for i in range(-2, 3):
            for j in range(-2, 3):
                f = tr.floor((cx + i, cy + j), z)
                if f is not None and f <= z + LIP and (cx + i, cy + j) not in tr.pit and not (up and f < z - LIP):
                    continue
                nx = min(max(at[0], (cx + i) * CELL), (cx + i + 1) * CELL)
                ny = min(max(at[1], (cy + j) * CELL), (cy + j + 1) * CELL)
                dx, dy = at[0] - nx, at[1] - ny
                far = math.hypot(dx, dy)
                if 0.01 < far < keep:
                    k = (keep - far) / far * 0.8
                    l, r = min(l, dx * k), max(r, dx * k)
                    u, d = min(u, dy * k), max(d, dy * k)
        return l + r, u + d


class Course:
    """A track's lines: from the start to its scoring zones in turn, and
    round them again. Zones a racer cannot get to are left out."""

    def __init__(self, track, first=0, jump=LOW):
        self.track, self.first, self.strong, self.jump = track, first, None, jump
        track.jump, track.used, track.pinch = jump, set(), set()
        x, y, z = track.drops[0][1:] if track.drops else (0.0, 0.0, 45.0)
        self.gates, self.legs = [], []       # (zone, x, y, floor); the line from each gate to the next
        n = len(track.zones)
        for i in range(n):
            k = (first + i) % n
            zx, zy, r = track.zones[k]
            pts = track.path(x, y, z, (zx, zy), r * 0.7)
            if not pts and track.z:
                # (in by a way too high to hop: as near it as there is)
                c = min(track.z, key=lambda c: math.dist(((c[0] + 0.5) * CELL, (c[1] + 0.5) * CELL), (zx, zy)))
                pts = track.path(x, y, z, ((c[0] + 0.5) * CELL, (c[1] + 0.5) * CELL), 10.0)
            if not pts or len(pts) < 40 and self.gates:
                continue        # (no way there; or it is in this zone already)
            if self.gates:
                line = self.roomier(Line(track, pts, z), x, y, z, (zx, zy), r * 0.7)
                self.legs.append(line)
                # The next, back past the same pillar, by its other side if
                # that is as short: no meeting head on where it is narrow.
                for q, room in zip(line.p, line.room):
                    if room < 10.0:
                        c = track.cell(*q)
                        track.used.update((c[0] + i, c[1] + j) for i in (-1, 0, 1) for j in (-1, 0, 1))
                x, y, z = pts[-1][:2] + (line.floor[-1],)
            else:
                x, y, z = pts[-1][:2] + (Line(track, pts, z).floor[-1],)
            self.gates.append((k, x, y, z))
        if len(self.gates) > 1:
            _, x0, y0, z0 = self.gates[0]
            pts = track.path(x, y, z, (x0, y0), 10.0)
            if pts:
                self.legs.append(self.roomier(Line(track, pts, z), x, y, z, (x0, y0), 10.0))
        # A leg that sets off back the way the last one came: there slowly
        # enough to turn round in the room there is.
        for a, b in zip(self.legs, self.legs[1:] + self.legs[:1]):
            m, n = min(4, len(a.p) - 1), min(4, len(b.p) - 1)
            t = abs(turn_to(bearing(a.p[-1][0] - a.p[-1 - m][0], a.p[-1][1] - a.p[-1 - m][1]),
                            bearing(b.p[n][0] - b.p[0][0], b.p[n][1] - b.p[0][1])))
            if t > 50.0:
                a.cusp = True

    def roomier(self, line, x, y, z, goal, radius):
        """That line, or one that keeps out of the gaps in it a wide racer
        sticks in, if there is one no more than some seconds longer."""
        def tight(l):
            out = {}                    # {point: metres too narrow}
            for i in range(3, len(l.p) - 3):
                a, b = l.p[i - 3], l.p[i + 3]
                d = math.dist(a, b)
                if l.room[i] < 12.0 and not any(l.slope[i - 3:i + 4]) and d and not self.track.hits(*l.p[i], l.floor[i]):
                    # (and as the pieces lie, square: a line bends through
                    # between two corners where a racer, being long, does not)
                    ux, uy = (b[0] - a[0]) / d, (b[1] - a[1]) / d
                    square = (0.0, 1.0) if abs(uy) > abs(ux) else (1.0, 0.0)
                    wide = min(sum(self.track.room_beside(*l.p[i], l.floor[i], *u)) for u in ((ux, uy), square))
                    if 0.0 < wide < 9.0:        # (0: a step ahead of it, that it jumps)
                        out[i] = 9.0 - wide
            return out

        def secs(l):
            return sum(math.dist(a, b) / v for a, b, v in zip(l.p, l.p[1:], l.v(GRIP[0])))
        best, narrow, most = line, tight(line), secs(line) + 2.0
        look = narrow
        for _ in range(3):
            if not look:
                break
            for i in look:
                c = self.track.cell(*line.p[i])
                self.track.pinch.update((c[0] + dx, c[1] + dy) for dx in (-1, 0, 1) for dy in (-1, 0, 1))
            pts = self.track.path(x, y, z, goal, radius)
            if not pts:
                break
            line = Line(self.track, pts, z)
            look = tight(line)
            if sum(look.values()) < sum(narrow.values()) - 1.0 and len(line.rides) <= len(best.rides) and secs(line) < most:
                best, narrow = line, look
        return best

    @classmethod
    def kept(cls, track, first, folder):
        """The lines as an earlier race left them in that folder - making
        them takes some seconds - or made, and left there for the next."""
        import hashlib
        import json
        with open(__file__, "rb") as f:
            key = hashlib.sha1(f.read().replace(b"\r\n", b"\n") + track.source + b"%d" % first).hexdigest()
        path = os.path.join(folder, re.sub("[^A-Za-z0-9 ]", "", track.name) + ".json")
        try:
            with open(path, encoding="utf-8") as f:
                kept = json.load(f)
            if kept["key"] == key:
                a, b = (kept[k] and cls.of(track, first, kept[k]) for k in ("lines", "strong"))
                a.strong = b or a
                if b:
                    b.jump = HIGH
                return a
        except (OSError, ValueError, KeyError, TypeError):
            pass
        a = cls(track, first)
        b = a.fit(RISE.index(HEAVIER))
        try:
            os.makedirs(folder, exist_ok=True)
            with open(path + ".new", "w", encoding="utf-8") as f:
                json.dump({"key": key, "lines": a.told(), "strong": b.told() if b is not a else None}, f, separators=(",", ":"))
            os.replace(path + ".new", path)
        except OSError:
            pass
        return a

    def told(self):
        return {"gates": self.gates, "legs": [{k: getattr(l, k) for k in Line.KEEPS} for l in self.legs]}

    @classmethod
    def of(cls, track, first, d):
        self = cls.__new__(cls)
        self.track, self.first, self.strong, self.jump = track, first, None, LOW
        self.gates, self.legs = [tuple(g) for g in d["gates"]], []
        for kept in d["legs"]:
            l = Line.__new__(Line)
            l.track, l.speeds = track, {}
            for k in Line.KEEPS:
                setattr(l, k, kept[k])
            l.p, l.rides = [tuple(q) for q in l.p], [tuple(q) for q in l.rides]
            self.legs.append(l)
        return self

    def fit(self, craft):
        """The lines for that craft: those of these, or, where they go up a
        wall that it need not, others."""
        if RISE[craft % len(RISE)][-1] < HIGH + 5.0:
            return self
        if self.strong is None:
            # (not over cracks: those it leaps at speed)
            self.strong = Course(self.track, self.first, HIGH) if any(l.rides for l in self.legs) and not self.track.cracks else self
        return self.strong

    def approach(self, x, y, z, leg=None):
        """The way from anywhere on to a leg - that one, or any: (the line
        there, the leg, where on it), or None."""
        on, self.track.jump = {}, self.jump
        for k, l in enumerate(self.legs):
            if leg is None or k == leg:
                for i, q in enumerate(l.p[:-3]):
                    on.setdefault(self.track.cell(*q), (k, i))
        pts = self.track.search(x, y, z, {c: self.legs[k].floor[i] for c, (k, i) in on.items()}, 0.0) if on else None
        if not pts:
            return None
        return (Line(self.track, pts, z) if len(pts) > 3 else None,) + on[self.track.cell(*pts[-1][:2])]


class Driver:
    """One racer's hands: where it is on its line, and the controls for the
    next tenth of a second or less."""

    def __init__(self, course, lane=0.0, pace=1.0, noise=0.0, craft=0, corner=1.0, seed=0):
        self.made = (course, lane, pace, noise, craft, corner, seed)
        self.course, self.lane, self.pace, self.noise = course, lane, pace, noise
        self.corner, self.seed = corner, seed       # (the share of its grip it dares use)
        self.ease, self.prey = 1.0, None            # (told by the hub: ease off; go for a racer there)
        self.grip, self.rise = GRIP[craft % len(GRIP)], RISE[craft % len(RISE)]
        self.line, self.i, self.leg = None, 0, 0
        self.then = None                # on a way back to its leg: where that comes in
        self.last = None                # (now, heading) of the tick before
        self.rate = 0.0                 # degrees a second it is turning
        self.slow_since = self.back_until = self.spin_until = 0.0
        self.spin = 0
        self.why = ""
        self.stuck = 0
        self.dodge = self.back_from = self.dive = self.below = self.pinned = 0.0
        self.ride = None                # (going up a slanted wall: the line, which of its rides, since when)
        self.over = None                # (up a slanted wall, and off it: the line, from where, to where)
        self.leap = False               # (that not by the wall, but straight off a ramp)
        self.retry = None               # the place on its line it goes back to, to try a wall again

    def again(self):
        """The same racer, put back somewhere."""
        return Driver(*self.made)

    # -- the line ---------------------------------------------------------

    def join(self, x, y, z, leg=None, heading=None):
        """On to the line nearest a place - its own leg's if it can see it,
        any leg's, else a new line made from here to the next gate."""
        best = None
        legs = self.course.legs
        for k in ([leg] if leg is not None else range(len(legs))):
            l = legs[k]
            for i, q in enumerate(l.p):
                d = math.dist(q, (x, y)) + 4.0 * max(0.0, l.floor[i] - z - 2.0)
                if heading is not None and i + 3 < len(l.p) and (best is None or d < best[0]):
                    d += abs(turn_to(heading, bearing(l.p[i + 3][0] - q[0], l.p[i + 3][1] - q[1])))
                if l.roof[i] < z:       # (it is over the roof of that)
                    continue
                if (best is None or d < best[0]) and i < len(l.p) - 3:
                    best = (d, k, i)
        if best and best[0] < 70.0 and self.course.track.sees(x, y, z, *legs[best[1]].p[best[2]]):
            self.line, self.leg, self.i, self.then = legs[best[1]], best[1], best[2], None
            return True
        way = self.course.approach(x, y, z, leg) or (self.course.approach(x, y, z) if leg is not None else None)
        if not way:
            return False
        l, k, i = way
        self.leg = k
        self.line, self.i, self.then = (l, 0, i) if l else (legs[k], i, None)
        return True

    def advance(self, x, y):
        """Along the line: the nearest point from a little back to well on;
        past its end, on to the next leg."""
        l = self.line
        if self.over and (self.over[0] is not l or self.i > self.over[2]):
            self.over, self.leap = None, False
        lo = max(0, self.i - 3, self.over[1] if self.over else 0)
        lo, hi = min(lo, len(l.p) - 1), min(len(l.p), max(self.i, lo) + 16)
        self.i = min(range(lo, hi), key=lambda i: math.dist(l.p[i], (x, y)))
        if self.i >= len(l.p) - 2 and self.then is not None:
            self.line, self.i, self.then = self.course.legs[self.leg], self.then, None
        elif self.i >= len(l.p) - 2 and self.course.legs:
            self.leg = (self.leg + 1) % len(self.course.legs)
            self.line, self.i = self.course.legs[self.leg], 0

    def open_way(self, door, i, j):
        """Whether what doors there are from point i of its line to j will be
        open as it glides over there."""
        l, s = self.line, 0.0
        for k in range(i, j):
            if door(l.p[k], l.p[k + 1], s, 0.0, 3.0 + s / 16.0) is not None:
                return False
            s += math.dist(l.p[k], l.p[k + 1])
        return True

    def climb(self, metres):
        """Seconds of a full pull from the ground to be that much higher."""
        for t0, t1, h0, h1 in zip(TIMES, TIMES[1:], self.rise, self.rise[1:]):
            if metres <= h1:
                return t0 + (t1 - t0) * max(0.0, metres - h0) / (h1 - h0)
        return TIMES[-1]

    def ahead(self, metres):
        """The place that far on along the line - over its end on to the next
        leg's - as (line, index)."""
        l, i, leg, then, n = self.line, self.i, self.leg, self.then, int(metres / Line.STEP + 0.5)
        while i + n > len(l.p) - 1 and self.course.legs:
            n -= len(l.p) - 1 - i
            if then is not None:
                l, i, then = self.course.legs[leg], then, None
            else:
                leg = (leg + 1) % len(self.course.legs)
                l, i = self.course.legs[leg], 0
            if n <= 0:
                break
        return l, min(len(l.p) - 1, i + max(0, n))

    # -- the controls -----------------------------------------------------

    def tick(self, now, x, y, z, vx, vy, vz, heading, door=None, others=()):
        """throttle 0..0x340, stick (left positive), pull (back positive),
        pedal (right positive), reverse: {..}. door(x, y, metres, v): how
        fast to come at a door, or None; others: racers' (x, y, vx, vy)."""
        out = {"throttle": 0x340, "stick": 0, "pull": 0, "pedal": 0, "reverse": False}
        v = math.hypot(vx, vy)
        dt = now - self.last[0] if self.last else 0.0
        if dt > 0.02:
            r = turn_to(self.last[1], heading) / dt
            self.rate += 0.5 * (max(-120.0, min(120.0, r)) - self.rate)
        if dt > 0.02 or not self.last:
            self.last = (now, heading)
        if not self.line and not self.join(x, y, z, None, heading):
            self.why = "lost"
            return out
        l = self.line
        if self.retry is not None and (self.retry >= len(l.p) or math.dist(l.p[self.retry], (x, y)) < 14.0 or now > self.retry_until):
            self.retry = None
        if self.retry is None:
            self.advance(x, y)
        else:
            self.i = self.retry
        l = self.line
        # A ledge too high to jump, by the slanted wall beside it: nose into
        # the wall, which carries it up, and held there till it is high
        # enough to get over (it sinks some 3 m/s in the air) and any door
        # on the way will be open; then round, and over.
        wall = None
        ride = next((q for q in l.rides if q[0] - 2 <= self.i <= q[1]), None)
        if self.ride and (not ride or self.ride[0] is not l or self.ride[1] != ride or now - self.ride[2] > 25.0):
            self.ride = None
        if ride and not self.ride and not self.over and self.i <= ride[2] + 1 and self.retry is None:
            self.ride, self.pinned = (l, ride, now), max(self.pinned, now)
        if self.ride:
            first, land, top = ride
            far = sum(math.dist(l.p[k], l.p[k + 1]) for k in range(top, land))
            enough = l.floor[land] + 4.0 + 0.10 * far + (3.0 if far > 20.0 else 0.0)
            enough = min(enough, min(l.roof[land:land + 6]) - 5.0 + 0.10 * far)     # (and in under what is over it)
            if z + 0.7 * max(0.0, vz) >= enough and (not door or self.open_way(door, top, land)):
                self.ride = None
                self.over = l, next((k for k in range(top, land) if not l.slope[k]), land), land
                self.i = max(self.i, self.over[1])
            elif math.dist(l.p[top], (x, y)) < 30.0:
                self.i = min(max(self.i, first), top)
                a, b = l.p[max(0, first - 2)], l.p[top]
                d = math.dist(a, b) or 1.0
                wall = b[0] + (b[0] - a[0]) * 25.0 / d, b[1] + (b[1] - a[1]) * 25.0 / d
        # A ramp taken fast throws it up, and a pull there carries on: it can
        # come at the ledge high enough to go straight on to it, past the
        # wall - which it must not do slowly, either: on one track there is a
        # crack of a metre before the ledge, out of every space.
        leap = None
        if not self.ride and not self.over and self.retry is None and v > 18.0:
            for q in l.rides:
                if 0 < q[0] - self.i <= 45:
                    base = min(l.floor[max(0, self.i - 30):q[0]])
                    back = next((k for k in range(q[0] - 1, max(0, q[0] - 45), -1) if l.floor[k] < l.floor[q[0] - 1] - 4.0), None)
                    if back is not None and self.i >= back - 3 and l.floor[q[0] - 1] < base + 25.0:
                        leap = q
                    break
        if leap:
            last = l.floor[leap[1]] + 2.0
            away = math.dist(l.p[leap[1]], (x, y))
            if (z > last or z > last - 14.0 and z + max(0.0, vz) ** 2 / 14.0 > last + 1.0) and away < 170.0 and (
                    not door or self.open_way(door, leap[0], leap[1])):
                self.over, self.leap = (l, leap[1] + 1, leap[1] + 4), True
                self.i, leap = leap[1] + 1, None
        elif self.over and self.leap and z + max(0.0, vz) ** 2 / 14.0 < l.floor[self.over[2]] + 0.5:
            # (it fell short, or struck something: by the wall, then)
            self.i = next((q[0] - 1 for q in l.rides if q[1] + 1 == self.over[1]), self.i)
            self.over, self.leap = None, False
        # Beside its line but down off the deck or the ramp that is on, with a
        # wall between: not on along it, but round to where it can get up.
        f = self.course.track.floor(self.course.track.cell(x, y), z)
        if (f is not None and self.retry is None and not self.ride and not self.over and l.floor[self.i] > f + LIP
                and l.fly[self.i] is None and not l.slope[self.i] and l.floor[self.i] > z - 1.0
                and not any(self.i - 4 < k < self.i + 5 for k in l.climbs) and (
                    math.dist(l.p[self.i], (x, y)) > 8.0 or self.course.track.ceiling(self.course.track.cell(x, y), f) < l.floor[self.i])):
            self.below = self.below or now
        else:
            self.below = 0.0
        if self.below and now - self.below > 1.2:
            self.below = now + 3.0      # (not again at once, if there is no way)
            k = self.i
            while k > 0 and (l.floor[k - 1] > f + LIP or l.slope[k - 1]):
                k -= 1
            if l.roof[self.i] - l.floor[self.i] > ROOM and self.course.track.ceiling(self.course.track.cell(x, y), f) < l.floor[self.i]:
                # Under the ledge it was to be on: out, and at that again
                # from well before it.
                k = next((q[0] - 5 for q in l.rides if abs(q[1] - k) < 4), k - 17)
                k = next((j for j in range(max(0, k), self.i) if self.course.track.sees(x, y, f, *l.p[j]) and l.floor[j] < f + LIP), None)
            else:
                k = None
            if k is not None and self.i - k > 5:
                self.retry, self.retry_until, self.below = k, now + 14.0, now + 14.0
                l = self.line
            else:
                self.join(x, y, z, self.leg)
                l = self.line
        q = l.p[self.i]
        a, b = l.p[max(0, self.i - 1)], l.p[min(len(l.p) - 1, self.i + 1)]
        d = math.dist(a, b) or 1.0
        right = ((x - q[0]) * -(b[1] - a[1]) + (y - q[1]) * (b[0] - a[0])) / d      # (metres right of the line)
        off = abs(right - max(-l.room[self.i] + 8.0, min(l.room[self.i] - 8.0, self.lane))) if l.room[self.i] > 8 else abs(right)
        if self.retry is None and not (self.over and self.leap) and math.dist(q, (x, y)) > 45.0 and now - getattr(self, "joined", 0) > 2.0:
            self.joined = now
            self.join(x, y, z, self.leg)
            l = self.line
        # where it will be when this reaches it
        lag = 0.15
        px, py = x + vx * lag, y + vy * lag
        look = max(14.0, min(55.0, 10.0 + 0.55 * v))
        tight = min(l.room[max(0, self.i - 2):self.i + 3 + int(1.6 * v / Line.STEP)])
        if tight < 6.0:
            look = max(12.0, 0.7 * look)
        tl, ti = self.ahead(look) if self.retry is None else (l, self.i)
        tx, ty = tl.p[ti]
        # Round a racer close ahead - to its freer side, and held to for a
        # second - and past one coming the other way on the right.
        lane = self.lane
        ch, sh = math.cos(math.radians(heading)), math.sin(math.radians(heading))
        if now > getattr(self, "dodge_until", 0.0):
            self.dodge = 0.0
            for ox, oy, ovx, ovy in others:
                dx, dy = ox - x, oy - y
                fwd, side = dx * sh - dy * ch, dx * ch + dy * sh
                closing = v - (ovx * sh - ovy * ch)
                if 0 < fwd < 10.0 + (1.5 if closing < v + 3.0 else 2.2) * max(0.0, closing) and abs(side) < (7.0 if closing < v + 3.0 else 10.0) and closing > 1.0 and v > 6.0:
                    self.dodge = 9.0 if closing > v + 3.0 or side <= 0 else -9.0
                    self.dodge_until = now + 1.0
        lane += self.dodge
        if self.noise:          # (a wandering hand)
            lane += self.noise * (math.sin(0.9 * now + 2.1 * self.seed) + 0.6 * math.sin(2.3 * now + self.seed))
        if self.prey and not self.dodge:
            dx, dy = self.prey[0] - x, self.prey[1] - y
            if 12.0 < dx * sh - dy * ch and abs(turn_to(heading, bearing(dx, dy))) < 45.0:
                a, b = tl.p[max(0, ti - 1)], tl.p[min(len(tl.p) - 1, ti + 1)]
                d = math.dist(a, b) or 1.0      # (as far to the side of the line as it is)
                lane = ((x + dx - tx) * -(b[1] - a[1]) + (y + dy - ty) * (b[0] - a[0])) / d
        # how fast here: the slowest the line says from here to where it will
        # be when the brakes have bitten
        limit, why, centre = min(l.v(self.grip * self.corner)[self.i:self.i + 2 + int(0.45 * v / Line.STEP)] or [40.0]), "line", False
        if self.over and self.leap:
            limit = max(limit, 45.0)
        limit = min(limit, 95.0 * self.pace) * self.ease

        if door:
            s = 0.0
            ride = next((q for q in l.rides if q[0] - 14 < self.i < q[1]), None)
            for j in range(self.i, min(len(l.p) - 1, self.i + 45)):
                a, b = l.p[j], l.p[j + 1]
                if ride and j < ride[1]:
                    # A door on the way over to a ledge: it cannot wait in the
                    # air, where it sinks, so it does before it goes up.
                    if self.i >= ride[0]:
                        break
                    here = sum(math.dist(l.p[k], l.p[k + 1]) for k in range(self.i, ride[0]))
                    d = door(a, b, s, v, here / 18.0 + 4.0 + max(0.0, s - here - 25.0) / 18.0)
                    if d is not None:
                        d = max(0.0, here - 8.0) * 0.8
                else:
                    d = door(a, b, s, v)
                if d is not None and d < limit:
                    limit, why = d, "door"
                if d is not None or s < 60.0 and any(abs(a[0] - e[0]) < 60 and abs(a[1] - e[1]) < 12 for e in self.course.track.doors):
                    centre = True
                s += Line.STEP
        if centre:
            lane = 0.0          # (through the middle of a door)
        if lane:
            a = tl.p[max(0, ti - 1)]
            b = tl.p[min(len(tl.p) - 1, ti + 1)]
            d = math.dist(a, b) or 1.0
            room = max(0.0, min(tl.room[ti], tight) - 9.0)
            k = max(-room, min(room, lane)) / d
            tx, ty = tx - (b[1] - a[1]) * k, ty + (b[0] - a[0]) * k
        if wall:
            tx, ty = wall
            limit, why = max(limit, 22.0), "wall"
        course = bearing(vx, vy) if v > 6.0 else heading
        want = bearing(tx - px, ty - py)
        err = turn_to(heading, want)
        if off > 9.0 and limit > 35.0:
            limit, why = max(30.0, limit - 2.0 * off), "off"
        # Steps and lintels ahead: how high to be, and slower if there is not
        # the time to climb or to sink by then.
        high, hop, roof = l.floor[self.i] + 2.4, False, l.roof[self.i]
        # There is no gravity to speak of: a racer keeps the height it has.
        # A pull lifts it well off the ground, by the cushion there; higher up
        # it hardly stops a dive. So over a step it holds the height it has,
        # or goes down to the ground and up off that: never a dive and half a
        # climb.
        over_floor = z - l.floor[self.i]
        hold, step, ledge, under = False, 0.0, 0.0, roof
        t = far = 0.0
        up = [h for h in l.fly[self.i:self.i + 3] if h is not None]
        ledges = set(l.climbs)
        if up and not self.ride and not self.over and z < up[0] - 4.0:
            # Too low by now for the glide it is on: down, and up off the
            # ground on to where that ends.
            k = next((k for k in range(self.i, len(l.p)) if l.fly[k] is None and not l.slope[k]), None)
            if k is not None and l.floor[k] > l.floor[self.i] + LIP and self.rise[-1] + 1.0 > l.floor[k] - l.floor[self.i]:
                ledges.add(k)
                up = []
        if l.slope[self.i] or l.slope[min(len(l.p) - 1, self.i + 1)]:
            up.append(max(l.floor[self.i:self.i + 3]))
        if up:
            high, hold = max(up) + 3.0, True
        peak = 0.0
        for j in range(self.i, min(len(l.p) - 1, self.i + 60)):
            far += math.dist(l.p[j], l.p[j + 1])
            t = far / max(26.0, v)
            f, top = l.floor[j + 1], l.roof[j + 1]
            if t < 3.0 and l.slope[j + 1]:
                peak = max(peak, f)             # (a slanted wall to ride up)
            if t < 0.9 and not hop:
                high = max(high, f + 2.4)       # (up a ramp before it is there)
            if t > 8.0:
                break
            under = min(under, top)
            d = max(1.0, far - 8.0)
            if j + 1 in ledges and under > f + 5.0:
                if z + 1.5 * min(0.0, vz) > f + 2.8:
                    if t < 7.0:
                        high, hold = max(high, f + 3.5), True
                else:
                    need = 0.3 + self.climb(f + 3.0 - min(z, l.floor[self.i] + 2.5))
                    step, ledge = max(step, f + 3.0 - z), max(ledge, f - l.floor[self.i])
                    if t < need + 0.9 + (over_floor / 6.0 if over_floor > 8.0 else 0.0):
                        high, hop = max(high, f + 4.0), True
                    if d / max(1.0, v) < need and d / need < limit:
                        limit, why = max(20.0, d / need), "climb"
            over = z + 3.0 - top
            if over > 0 and z < top + 40.0:
                need = 0.4 + max(0.0, over + max(0.0, vz)) / 5.0
                if t < need + 1.0:
                    roof = min(roof, top)
                if d / max(1.0, v) < need and d / need < limit:
                    limit, why = max(20.0, d / need), "duck"
        if peak > l.floor[self.i] + LIP and not l.slope[self.i]:
            if peak + 2.0 > z:
                high, hop = max(high, peak + 3.0), True
        if abs(err) > 60.0:
            # Nearly behind: round on the pedals, thrusting once it is past
            # square to the way it slides.
            self.spin = self.spin if self.spin and abs(err) > 150.0 else (1 if err > 0 else -1)
            out["pedal"] = 0x80 * self.spin
            # (braking till then)
            past = abs(turn_to(course, heading))
            out["throttle"] = 0x340 if v > 8.0 and not 75.0 < past < 105.0 else 0
            out["reverse"] = v > 8.0 and past <= 90.0
            why = "round"
        else:
            self.spin = 0
            # Pure pursuit: the curve through the point ahead, held against
            # the turn already under way (its bank takes a moment).
            if v > 4.0:
                k = 2.0 * math.sin(math.radians(err)) / max(10.0, math.hypot(tx - px, ty - py))
                w = math.degrees(k * v)
                side = math.radians(w + 0.6 * (w - self.rate)) * v / self.grip
            else:
                side = err / 40.0
            out["stick"] = -int(max(-1.0, min(1.0, side)) * 0x80)
            slide = turn_to(heading, course) if v > 8.0 else 0.0
            if abs(err) > 25.0 and v < 25.0:
                out["pedal"] = int(max(-1.0, min(1.0, err / 45.0)) * 0x80)
            self.braking = v > limit + (0.5 if getattr(self, "braking", False) else 3.0) and abs(slide) < 40.0
            if self.braking:
                out["reverse"] = True
                out["throttle"] = 0x340
            elif v > limit + 1.5:
                out["throttle"] = 0
            elif v > limit - 1.0:
                out["throttle"] = int(0x340 * min(1.0, DRAG * v / THRUST + 0.1))
        # Height: as low as the floor allows - it is fastest there - but up in
        # time for a step, and down in time for a lintel. The pull works on
        # where the height is going, not where it is. (climb: below.)
        aim = min(high, roof - 3.5)
        e = aim - z - 0.8 * vz
        if hop:
            if e > 0.5 or e < -3.0:
                out["pull"] = int(max(-1.0, min(1.0, e / 3.0)) * 0x80)
        elif hold:
            rise = max(-4.0, min(6.0, (aim - z) / 2.0))
            out["pull"] = int(max(-1.0, min(1.0, (rise - vz) / 3.0)) * 0x80) if abs(rise - vz) > 0.7 else 0
        elif e < -1.0 or e > 0.8:
            out["pull"] = int(max(-1.0, min(1.0, e / 4.0)) * 0x80)
        if leap or self.over and self.leap and self.over[0] is l:   # (up off the ramp, and level over the ledge)
            q = leap or (0, min(self.over[1], len(l.p) - 1))
            # (a climb dies away by 7 m/s2 with the stick pushed: what it will come to)
            top = z + (vz * vz / 14.0 if vz > 0 else 0.8 * vz)
            out["pull"] = int(max(-1.0, min(1.0, (l.floor[min(q[1], len(l.p) - 1)] + 4.0 - top) / 3.0)) * 0x80)
            if why == "duck" or limit < 40.0:
                self.braking = False
                out["reverse"], out["throttle"] = False, 0x340
        if out["pull"] > 0 and why == "line":
            why = "hop"
        # It is the thrust that lifts it, nose up: none, or reverse, and it
        # sinks. Slower first, then up.
        if hop and out["pull"] > 0x20 and why != "round":
            if v > limit + 6.0:
                out["pull"] = 0
            else:
                out["throttle"], out["reverse"], self.braking = 0x340, False, False
        # The same thrust, nose down, drives it down: shut, it only sinks.
        if out["pull"] < -0x40 and why == "duck" and v < limit + 6.0:
            out["throttle"], out["reverse"], self.braking = 0x340, False, False
        # Too low in mid-air for the step ahead, where a pull hardly lifts:
        # down to the ground, slowly, and up off that - if it can jump so
        # high (a light one cannot: it needs the wall it came by).
        if hop and over_floor > 7.0 and step > 3.0 and vz < 1.0 and self.rise[-1] + 1.0 > ledge and why != "round":
            self.dive = now + 3.0
        if over_floor < 4.0:
            self.dive = 0.0
        if now < self.dive:
            out["pull"], why = -0x80, "hop"
            if v > 22.0:
                out["reverse"] = True
        # Stopped with the throttle open: back off a moment, then on.
        if v < 3.0 and limit > 5.0 and why != "round" and out["throttle"] > 0x100:
            self.slow_since = self.slow_since or now
        else:
            self.slow_since = 0.0
        if wall:
            self.slow_since = 0.0
            if v > 2.0 or vz > 0.7 or z >= enough or not out["throttle"]:
                self.pinned = now
            elif now - self.pinned > 1.8:
                # Against the plain wall beside the slanted one: back, and at
                # it again from the line before it.
                self.pinned, self.back_from = now + 2.0, now
                self.stuck += 1
                self.back_until = now + 1.6 + 0.6 * min(3, self.stuck)
                self.ride, self.i = None, max(0, first - 4)
                if self.stuck > 2:
                    self.retry, self.retry_until, self.stuck = max(0, first - 7), now + 12.0, 0
            out["pull"] = 0x80 if z > l.floor[max(0, first - 2)] + 4.0 and z + max(0.0, vz) < enough + 2.0 and v < 12.0 else 0
            if out["throttle"] and abs(err) < 60.0:
                out["reverse"], self.braking = False, False
                out["throttle"] = 0x340 if z + 1.2 * max(0.0, vz) < enough + 2.0 else 0
            why = "wall"
        if v > 15.0:
            self.stuck = 0
        if self.slow_since and now - self.slow_since > 1.5:
            self.stuck += 1
            low = next((q for q in l.rides if q[0] - 2 <= self.i <= q[1]), None)
            if low and z < l.floor[low[1]] + 1.0 and not wall:      # (it did not get over: up the wall again)
                self.over = self.ride = None
                self.retry, self.retry_until, self.stuck = max(0, low[0] - 7), now + 15.0, 0
            rode = [j for j in range(max(0, self.i - 45), self.i + 1) if l.fly[j] is not None or l.slope[j]]
            if step > self.rise[-1] - 3.0 and self.stuck > 1 and rode:
                self.retry, self.retry_until = max(0, rode[0] - 6), now + 15.0
            elif ledge > 12.0 and self.rise[-1] + 1.0 > ledge and self.retry is None:
                # (a jump that wants all the way it has to get up in: from there)
                self.retry, self.retry_until = max(0, self.i - 15), now + 14.0
            self.back_from = now
            self.back_until, self.slow_since = now + (3.0 + max(5.0, step) / 4.0 if step else 1.0) + 1.0 * min(4, self.stuck), 0.0
        if now < self.back_until and v < 2.0 and now - self.back_from > 1.2:
            self.back_until = 0.0       # (something behind it)
        if now < self.back_until:
            out.update(reverse=True, throttle=0x340, stick=0, pull=0,
                       pedal=int(max(-1.0, min(1.0, err / 45.0)) * 0x80) if self.back_until - now < 0.7 else 0)
            why = "back"
        self.why, self.limit, self.err, self.off = why, limit, err, off
        return out


def keep_lines(home, name, folder):
    import time
    t = time.time()
    track = Track(home, name)
    course = Course.kept(track, track.first_zone(), folder)
    return "%s: %d of %d zones, %.0f s" % (name, len(course.gates), len(track.zones), time.time() - t)


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    import time
    if "--lines" in argv:
        from concurrent.futures import ProcessPoolExecutor
        folder = argv[argv.index("--lines") + 1]
        where = os.path.join(argv[1], "Scenarios")
        with ProcessPoolExecutor(max(1, (os.cpu_count() or 2) // 2)) as pool:
            for done in [pool.submit(keep_lines, argv[1], n, folder) for n in sorted(os.listdir(where)) if "." not in n]:
                print(done.result(), flush=True)
        return
    t = time.time()
    track = Track(argv[1], argv[2])
    t1 = time.time()
    course = Course(track)
    print("%s: %d cells to ride, map %.1f s, lines %.1f s; %d of %d zones" % (
        argv[2], len(track.z), t1 - t, time.time() - t1, len(course.gates), len(track.zones)))
    for g, l in zip(course.gates, course.legs):
        secs = sum(math.dist(a, b) / v for a, b, v in zip(l.p, l.p[1:], l.v(GRIP[0])))
        print("  from zone %d: %.0f m, %.0f s at the line's speeds, climbs %s" % (
            g[0], sum(math.dist(a, b) for a, b in zip(l.p, l.p[1:])), secs,
            [(round(l.p[i][0]), round(l.p[i][1]), round(l.floor[i] - l.floor[i - 1])) for i in l.climbs]))
    if "--png" in argv:
        from PIL import Image
        xs, ys = [c[0] for c in track.space], [c[1] for c in track.space]
        x0, y0 = min(xs), min(ys)
        im = Image.new("RGB", (max(xs) - x0 + 1, max(ys) - y0 + 1))
        px = im.load()
        for c in track.space:
            px[c[0] - x0, c[1] - y0] = (60, 20, 20)
        for c, v in track.clear.items():
            px[c[0] - x0, c[1] - y0] = (40, 60 + int(min(60, v) * 2), 110)
        for l in course.legs:
            for (a, b), v in zip(l.p, l.v(GRIP[0])):
                c = track.cell(a, b)
                px[c[0] - x0, c[1] - y0] = (255, int(min(255, v * 2.7)), 0)
        im.save(argv[argv.index("--png") + 1])


if __name__ == "__main__":
    main(sys.argv)
