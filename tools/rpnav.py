#!/usr/bin/env python3
"""Where a Red Planet racer can go: a grid of the track, for the CPU racers.

A track is its scenario's class 3 lines - a model, a place, a heading, a
scale - and each model states its own bounding box (model.py: header words
9-15, x, height and z, each min and max). Red Planet's tracks are built of
sections - a length of tunnel, a room - each one model with its floor, walls
and roof, so a section's footprint is where a racer CAN go: the grid starts
all wall, each large piece's footprint (turned by its heading, scaled, and scenery
wider than BACKDROP left out) is made free, and then the small
pieces tall enough to be pillars and blocks are walls again, padded. A route
is a breadth-first walk of the free cells.

What it is not: the pod's own collision. A ramp, a gap, a moving part is not
known here; a racer that still meets something backs off and tries again
(hub.py).

usage: rpnav.py <Game Files> <scenario> [--png FILE]   the grid, and a route
       from the first start line to each scoring zone
"""
import collections
import heapq
import math
import os
import struct
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import model  # noqa: E402

CELL = 10.0
PAD = float(os.environ.get("RPNAV_PAD", "4"))   # round a thing in the way: a racer is 2.8 m wide (its collision box); 7 shut the 22 m gaps between blocks, and racers took the wall-side lanes and wrecked
FREE, WALL, OPEN = 0, 1, 2
COST = {FREE: 1, OPEN: 12}        # a cell's cost: a section's floor, ground between (only where it must)
SECTION = 60.0                  # a piece this wide both ways is a floor to ride on
TALL = 20.0                     # a smaller piece this tall is in the way
LOW = 8.0                       # ... or this tall, on the ground (a racer hits a 10 m block)
GAP = int(120.0 / CELL) + 1        # track within this many cells both sides: a gap, not rock
BACKDROP = 500.0
ABOVE = bool(os.environ.get("RPNAV_ABOVE"))
SIDE = float(os.environ.get("RPNAV_SIDE", "20"))     # metres by a section's edge to keep off: its wall is in its box
RIDE = (8.0, 25.0)              # the heights a racer rides through: anything there is in its way                # wider than this is scenery round the track, not floor


def lines(path):
    text = open(path, "rb").read().decode("mac-roman", "replace")
    return [l.split() for l in text.replace("\r", "\n").split("\n")]


class Nav:
    def __init__(self, game_files, scenario):
        res = os.path.join(game_files, "Cockpit Software")
        name = next((n for n in os.listdir(res) if n.lower().endswith("_ti_res")), None)
        arc = model.archive(open(os.path.join(res, name), "rb").read()) if name else {}
        rows = lines(os.path.join(game_files, "Scenarios", scenario))
        self.drops = [(float(f[1]), float(f[2]), float(f[3])) for f in rows if len(f) == 5 and f[4] == "-1"
                      and f[0] != "-1"]
        ride = sum(d[2] for d in self.drops) / len(self.drops) if self.drops else 40.0
        self.zones = [(float(f[2]), float(f[3])) for f in rows if len(f) >= 4 and f[0] == "15"]
        pieces = []
        steps = []      # sections whose floor is not the ground's: a step, a ramp
        for f in rows:
            if len(f) < 8 or f[0] != "3":
                continue
            try:
                sid, x, y, z, h, s = int(f[1]), float(f[2]), float(f[3]), float(f[4]), float(f[5]), float(f[6])
            except ValueError:
                continue
            d = arc.get(sid)
            if not d or len(d) < 64:
                continue
            b = [model.f32(v) for v in struct.unpack(">16I", d[:64])[9:16]]
            s = s or 1.0
            # (A shallow step, to 15 m: a deeper one - a ramp a racer must
            # take at speed to climb - is not slow ground: racers held to
            # 24 m/s stuck at its foot.)
            if -15.0 <= b[2] * s < -1.0 and min(b[1] - b[0], b[5] - b[4]) * s >= 45.0:
                steps.append((x, y, h, b[0] * s, b[1] * s, b[4] * s, b[5] * s))
            # (A bar across the way at a racer's height is slow ground too:
            # the way round it is narrow.)
            if min(b[1] - b[0], b[5] - b[4]) * s < 20.0 and max(b[1] - b[0], b[5] - b[4]) * s >= 40.0 and                     z - b[3] * s < 18.0 and z - b[2] * s > 12.0 and (b[3] - b[2]) * s <= 15.0:
                steps.append((x, y, h, b[0] * s, b[1] * s, b[4] * s, b[5] * s))
            # (A piece's z is its top: a floor slab of height 0..10 is placed
            # at 10. Its height range above the ground is z less its box's.)
            lo, hi = z - b[3] * s, z - b[2] * s
            if ABOVE and lo > -2.0 and max(b[1] - b[0], b[5] - b[4]) * s < SECTION:
                # (RPNAV_ABOVE: heights negative up, as the sections' walls
                # are, 0..60 placed at 0 standing -60..0 - a small piece
                # reaching no higher than the ground is under it: no wall.)
                continue
            pieces.append((x, y, h, b[0] * s, b[1] * s, b[4] * s, b[5] * s, (b[3] - b[2]) * s,
                           max((b[3] - b[2]) * s, (b[3] - b[2]) * s * TALL / LOW if lo < 4.0 else 0.0), lo, hi))
        def block(x0, x1, z0, z1, real):
            """A block in a lane, not a floor: under 100 m both ways and
            15 to 40 m tall (Otto Bahn's 60 x 50 x 25 in mid-corridor). A
            section racers ride through is 140 wide, or long."""
            return max(x1 - x0, z1 - z0) < 100.0 and 15.0 <= real <= 40.0 and min(x1 - x0, z1 - z0) >= 20.0
        xs = [p[0] for p in pieces] + [d[0] for d in self.drops] + [z[0] for z in self.zones]
        ys = [p[1] for p in pieces] + [d[1] for d in self.drops] + [z[1] for z in self.zones]
        if not xs:
            xs, ys = [0.0], [0.0]
        self.x0, self.y0 = min(xs) - 200, min(ys) - 200
        self.w = int((max(xs) + 200 - self.x0) / CELL) + 1
        self.h = int((max(ys) + 200 - self.y0) / CELL) + 1
        self.grid = bytearray([OPEN]) * (self.w * self.h)
        for x, y, h, x0, x1, z0, z1, real, tall, lo, hi in pieces:
            # (Or a half-length one: a ramp at a track's end is 140 x 50.)
            if x1 - x0 <= BACKDROP and z1 - z0 <= BACKDROP and min(x1 - x0, z1 - z0) >= 45.0 and max(x1 - x0, z1 - z0) >= SECTION and not block(x0, x1, z0, z1, real):
                self.mark(x, y, h, x0, x1, z0, z1, FREE)
        for x, y, h, x0, x1, z0, z1, real, tall, lo, hi in pieces:
            # (Long thin ones too: a wall strip down a section's side, 20
            # high - not the low rails down a lane, which racers ride by.)
            if block(x0, x1, z0, z1, real) or (not (x1 - x0 >= SECTION and z1 - z0 >= SECTION) and (
                    (tall >= TALL and (max(x1 - x0, z1 - z0) < SECTION or (min(x1 - x0, z1 - z0) < 20.0 and real >= 15.0)))
                    or (min(x1 - x0, z1 - z0) < 20.0 and lo < 18.0 and hi > 12.0 and real <= 15.0))):
                # (The last: a bar across the way at the height a racer rides
                # - Choices' 61, 100 m wide, 10 to 20 m up; racers stopped
                # dead on it and went round its ends.)
                # (At least a cell thick: a cell is wall when its centre is
                # in the box, and Kiwis Karma's wall between two levels, 0 m
                # thick, padded 4, fell between the centres - and racers
                # drove into it.)
                px = max(PAD, (CELL - (x1 - x0)) / 2.0 + 0.5)
                pz = max(PAD, (CELL - (z1 - z0)) / 2.0 + 0.5)
                self.mark(x, y, h, x0 - px, x1 + px, z0 - pz, z1 + pz, WALL)
        # The doors (class 14, shape 59): two leaves across the way that
        # slide aside (0x02120EF6), open from the start (hub.py sends them
        # so). Open, read from a pod's memory: a door at 180 has its leaves
        # at x +22.5..+90 and -80..-29 of its centre, over y -15..0; one at 0
        # the mirror, -90..-22.5 and +29..+80 over y 0..+15. The way through
        # is the middle fifty metres; the leaves are wall.
        for f in rows:
            if len(f) >= 7 and f[0] == "14":
                try:
                    x, y, h = float(f[2]), float(f[3]), float(f[5])
                except ValueError:
                    continue
                # (Out past the corridor's walls too: the grid takes the
                # ground between sections for open, and would go round.)
                if abs(h - 180.0) < 1.0:
                    leaves, by0, by1 = ((22.5, 250.0), (-250.0, -29.0)), y - 15, y
                else:
                    leaves, by0, by1 = ((-250.0, -22.5), (29.0, 250.0)), y, y + 15
                for lx0, lx1 in leaves:
                    self.wall_box(x + lx0 - 4, x + lx1 + 4, by0 - 4, by1 + 4)
        # A start line is always open, and what the racers stand on there
        # (a raised pad - they drop in at its height) is no wall: 30 m round
        # each place on it.
        r = int(30.0 / CELL)
        for x, y, _ in self.drops:
            c = self.cell(x, y)
            for dy in range(-r, r + 1):
                for dx in range(-r, r + 1):
                    if 0 <= c[0] + dx < self.w and 0 <= c[1] + dy < self.h and                             self.grid[(c[1] + dy) * self.w + c[0] + dx] == WALL:
                        self.grid[(c[1] + dy) * self.w + c[0] + dx] = FREE
            if 0 <= c[0] < self.w and 0 <= c[1] < self.h:
                self.grid[c[1] * self.w + c[0]] = FREE
        # A cell by a wall or the section's edge costs more: a route keeps
        # to the middle of its lane, as a racer at speed must.
        self.edge = bytearray(self.w * self.h)
        for cy in range(self.h):
            for cx in range(self.w):
                if self.grid[cy * self.w + cx] != FREE:
                    continue
                # (3: by it; 1: a cell further in)
                for r, v in ((round(40 / CELL), 1), (round(20 / CELL), 3)):
                    for dx in range(-r, r + 1):
                        for dy in range(-r, r + 1):
                            nx, ny = cx + dx, cy + dy
                            if not (0 <= nx < self.w and 0 <= ny < self.h) or self.grid[ny * self.w + nx] != FREE:
                                self.edge[cy * self.w + cx] = v
        # Ground between sections with track on both sides of it (within
        # six cells, along x or along y) is a gap in the track - a jump, a
        # short piece the grid does not know. Ground beyond the track's
        # sides is rock, not a short cut: five times dearer.
        # The outer 10 m of a section, by its wall (the ground beyond it):
        # a racer there scrapes the wall - the wrecks at x 60 of a 70 m
        # half-width. Dear, not shut: a narrow way may need it.
        self.side = bytearray(self.w * self.h)
        r = max(1, int(SIDE / CELL))
        for cy in range(self.h):
            for cx in range(self.w):
                if self.grid[cy * self.w + cx] != FREE:
                    continue
                for dx in range(-r, r + 1):
                    for dy in range(-r, r + 1):
                        nx, ny = cx + dx, cy + dy
                        if 0 <= nx < self.w and 0 <= ny < self.h and self.grid[ny * self.w + nx] == OPEN:
                            self.side[cy * self.w + cx] = 1
        self.rock = bytearray(self.w * self.h)
        def track(cx, cy):
            return 0 <= cx < self.w and 0 <= cy < self.h and self.grid[cy * self.w + cx] == FREE
        for cy in range(self.h):
            for cx in range(self.w):
                if self.grid[cy * self.w + cx] != OPEN:
                    continue
                along_y = any(track(cx, cy - k) for k in range(1, GAP)) and any(track(cx, cy + k) for k in range(1, GAP))
                along_x = any(track(cx - k, cy) for k in range(1, GAP)) and any(track(cx + k, cy) for k in range(1, GAP))
                if not (along_y or along_x):
                    self.rock[cy * self.w + cx] = 1
        # Where the floor changes height (a section reaching below the
        # ground, and 30 m round it): a racer there at full speed meets the
        # lip and stops dead - the CPU racers' worst bumps. Slow ground.
        self.slow = bytearray(self.w * self.h)
        keep = self.grid
        self.grid = bytearray(self.w * self.h)
        for x, y, h, x0, x1, z0, z1 in steps:
            self.mark(x, y, h, x0 - 30, x1 + 30, z0 - 30, z1 + 30, 1)
        self.slow, self.grid = self.grid, keep
        self.routes = {}

    def is_slow(self, x, y):
        c = self.cell(x, y)
        return 0 <= c[0] < self.w and 0 <= c[1] < self.h and self.slow[c[1] * self.w + c[0]] == 1

    def mark(self, x, y, heading, x0, x1, z0, z1, what):
        """A piece's footprint, set to what. Model x is the map's x and model
        z the map's -y (the display list's axes, RENDERING.md), turned by the
        heading."""
        a = math.radians(heading)
        ca, sa = math.cos(a), math.sin(a)
        corners = []
        for mx in (x0, x1):
            for mz in (z0, z1):
                rx, rz = mx * ca + mz * sa, -mx * sa + mz * ca
                corners.append((x + rx, y - rz))
        cx0, cy0 = self.cell(min(c[0] for c in corners), min(c[1] for c in corners))
        cx1, cy1 = self.cell(max(c[0] for c in corners), max(c[1] for c in corners))
        # The rectangle, turned: a cell is in it when its centre is.
        def inside(px, py):
            dx, dy = px - x, -(py - y)
            mx, mz = dx * ca - dy * sa, dx * sa + dy * ca
            return x0 <= mx <= x1 and z0 <= mz <= z1
        for cy in range(max(0, cy0), min(self.h, cy1 + 1)):
            for cx in range(max(0, cx0), min(self.w, cx1 + 1)):
                if inside(self.x0 + (cx + 0.5) * CELL, self.y0 + (cy + 0.5) * CELL):
                    self.grid[cy * self.w + cx] = what

    def wall_box(self, x0, x1, y0, y1):
        """An upright box in the map's own axes, made wall: each cell whose
        centre is in it, or the box's own cells when it is thinner than one."""
        cx0, cy0 = self.cell(x0, y0)
        cx1, cy1 = self.cell(x1, y1)
        for cy in range(max(0, cy0), min(self.h, cy1 + 1)):
            for cx in range(max(0, cx0), min(self.w, cx1 + 1)):
                px, py = self.centre((cx, cy))
                if (x0 <= px <= x1 or cx0 == cx1) and (y0 <= py <= y1 or cy0 == cy1 or y1 - y0 < CELL * 2):
                    self.grid[cy * self.w + cx] = WALL

    def cell(self, x, y):
        return int((x - self.x0) // CELL), int((y - self.y0) // CELL)

    def centre(self, c):
        return self.x0 + (c[0] + 0.5) * CELL, self.y0 + (c[1] + 0.5) * CELL

    def free(self, c):
        return 0 <= c[0] < self.w and 0 <= c[1] < self.h and self.grid[c[1] * self.w + c[0]] != WALL

    def nearest_free(self, c, reach=int(240 / CELL)):
        if self.free(c):
            return c
        for r in range(1, reach):
            for dx in range(-r, r + 1):
                for dy in (-r, r):
                    for cc in ((c[0] + dx, c[1] + dy), (c[0] + dy, c[1] + dx)):
                        if self.free(cc):
                            return cc
        return None

    def distances(self, goal):
        """Every free cell's distance in cells to the goal, cached a goal."""
        if goal in self.routes:
            return self.routes[goal]
        dist = self.plan(goal)
        self.routes[goal] = dist
        return dist

    def replan(self):
        """Every goal planned again (after a wall was learned), then put in
        place at once: a reader meanwhile has the old plans, never none."""
        self.routes = {goal: self.plan(goal) for goal in list(self.routes)}

    def block(self, x, y, r=1):
        """A place learned to be in the way (a racer stuck there): wall, r
        cells round it."""
        c = self.cell(x, y)
        for dx in range(-r, r + 1):
            for dy in range(-r, r + 1):
                n = (c[0] + dx, c[1] + dy)
                if 0 <= n[0] < self.w and 0 <= n[1] < self.h:
                    self.grid[n[1] * self.w + n[0]] = WALL

    def plan(self, goal):
        g = self.nearest_free(self.cell(*goal))
        dist = {}
        if g:
            dist[g] = 0
            q = [(0, g)]
            while q:
                d, c = heapq.heappop(q)
                if d > dist.get(c, 1 << 30):
                    continue
                for dx, dy in ((1, 0), (-1, 0), (0, 1), (0, -1), (1, 1), (1, -1), (-1, 1), (-1, -1)):
                    n = (c[0] + dx, c[1] + dy)
                    if not self.free(n) or (dx and dy and not (self.free((c[0] + dx, c[1])) and self.free((c[0], c[1] + dy)))):
                        continue
                    i = n[1] * self.w + n[0]
                    nd = d + (COST[self.grid[i]] * (5 if self.rock[i] else 1) + 2 * self.edge[i] + 20 * self.side[i]) * (1.41 if dx and dy else 1.0)
                    if nd < dist.get(n, 1 << 30):
                        dist[n] = nd
                        heapq.heappush(q, (nd, n))
        return dist

    def waypoint(self, x, y, goal, ahead=5, smooth=True):
        """Where to steer for, on the way to goal: a few cells down the
        route from (x, y). None when the goal cannot be reached from here."""
        dist = self.distances(goal)
        c = self.nearest_free(self.cell(x, y), int(80 / CELL))
        if c is None or c not in dist:
            return None
        for _ in range(ahead):
            best = min(((c[0] + dx, c[1] + dy) for dx in (-1, 0, 1) for dy in (-1, 0, 1)),
                       key=lambda n: dist.get(n, 1 << 30))
            if dist.get(best, 1 << 30) >= dist[c]:
                break
            c = best
        # The middle of the free cells round it: off a lane's edge.
        pts = [self.centre((c[0] + dx, c[1] + dy)) for dx in (-1, 0, 1) for dy in (-1, 0, 1)
               if 0 <= c[0] + dx < self.w and 0 <= c[1] + dy < self.h
               and self.grid[(c[1] + dy) * self.w + c[0] + dx] == FREE]
        inner = [q for q in pts if not self.side[self.cell(*q)[1] * self.w + self.cell(*q)[0]]]
        pts = inner or pts      # (off the wall's side when there is room)
        if pts and smooth:
            return sum(p[0] for p in pts) / len(pts), sum(p[1] for p in pts) / len(pts)
        return self.centre(c)

    def route(self, x, y, goal, n=int(8000 / CELL)):
        pts = [(x, y)]
        for _ in range(n):
            w = self.waypoint(pts[-1][0], pts[-1][1], goal, 1, smooth=False)
            if w is None or w == pts[-1]:
                break
            pts.append(w)
            if math.hypot(w[0] - goal[0], w[1] - goal[1]) < CELL * 2:
                break
        return pts


def main(argv):
    if len(argv) < 3:
        sys.exit(__doc__)
    nav = Nav(argv[1], argv[2])
    blocked = sum(nav.grid)
    print("%s: %d x %d cells of %.0f, %d blocked; %d start lines, %d scoring zones" % (
        argv[2], nav.w, nav.h, CELL, blocked, len(nav.drops), len(nav.zones)))
    routes = []
    if nav.drops:
        sx, sy, _ = nav.drops[0]
        for z in nav.zones:
            r = nav.route(sx, sy, z)
            ok = math.hypot(r[-1][0] - z[0], r[-1][1] - z[1]) < CELL * 3
            print("  to zone (%.0f, %.0f): %s, %d steps" % (z[0], z[1], "reached" if ok else "NOT reached", len(r)))
            routes.append(r)
    if "--png" in argv:
        from PIL import Image, ImageDraw
        im = Image.new("RGB", (nav.w, nav.h), (10, 10, 10))
        px = im.load()
        for cy in range(nav.h):
            for cx in range(nav.w):
                v = nav.grid[cy * nav.w + cx]
                px[cx, cy] = (120, 70, 50) if v == FREE else (60, 20, 20) if v == WALL else (10, 10, 10)
        im = im.resize((nav.w * 3, nav.h * 3), Image.NEAREST)
        d = ImageDraw.Draw(im)
        for r in routes:
            d.line([((x - nav.x0) / CELL * 3, (y - nav.y0) / CELL * 3) for x, y in r], fill=(80, 220, 255), width=2)
        for x, y, _ in nav.drops:
            d.ellipse([(x - nav.x0) / CELL * 3 - 3, (y - nav.y0) / CELL * 3 - 3, (x - nav.x0) / CELL * 3 + 3, (y - nav.y0) / CELL * 3 + 3], fill=(255, 220, 0))
        for x, y in nav.zones:
            d.rectangle([(x - nav.x0) / CELL * 3 - 5, (y - nav.y0) / CELL * 3 - 5, (x - nav.x0) / CELL * 3 + 5, (y - nav.y0) / CELL * 3 + 5], outline=(0, 255, 0), width=2)
        im.save(argv[argv.index("--png") + 1])


if __name__ == "__main__":
    main(sys.argv)
