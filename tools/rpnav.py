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

CELL = 20.0
PAD = 10.0                      # a racer's half-width, and a little
FREE, WALL, OPEN = 0, 1, 2
COST = {FREE: 1, OPEN: 4}         # a cell's cost: a section's floor, ground between
SECTION = 60.0                  # a piece this wide both ways is a floor to ride on
TALL = 20.0                     # a smaller piece this tall is in the way
BACKDROP = 500.0                # wider than this is scenery round the track, not floor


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
            pieces.append((x, y, h, b[0] * s, b[1] * s, b[4] * s, b[5] * s, (b[3] - b[2]) * s))
        xs = [p[0] for p in pieces] + [d[0] for d in self.drops] + [z[0] for z in self.zones]
        ys = [p[1] for p in pieces] + [d[1] for d in self.drops] + [z[1] for z in self.zones]
        if not xs:
            xs, ys = [0.0], [0.0]
        self.x0, self.y0 = min(xs) - 200, min(ys) - 200
        self.w = int((max(xs) + 200 - self.x0) / CELL) + 1
        self.h = int((max(ys) + 200 - self.y0) / CELL) + 1
        self.grid = bytearray([OPEN]) * (self.w * self.h)
        for x, y, h, x0, x1, z0, z1, tall in pieces:
            if SECTION <= x1 - x0 <= BACKDROP and SECTION <= z1 - z0 <= BACKDROP:
                self.mark(x, y, h, x0, x1, z0, z1, FREE)
        for x, y, h, x0, x1, z0, z1, tall in pieces:
            if not (x1 - x0 >= SECTION and z1 - z0 >= SECTION) and tall >= TALL and max(x1 - x0, z1 - z0) < SECTION:
                self.mark(x, y, h, x0 - PAD, x1 + PAD, z0 - PAD, z1 + PAD, WALL)
        for x, y, _ in self.drops:     # (a start line is always open)
            c = self.cell(x, y)
            if 0 <= c[0] < self.w and 0 <= c[1] < self.h:
                self.grid[c[1] * self.w + c[0]] = FREE
        self.routes = {}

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

    def cell(self, x, y):
        return int((x - self.x0) // CELL), int((y - self.y0) // CELL)

    def centre(self, c):
        return self.x0 + (c[0] + 0.5) * CELL, self.y0 + (c[1] + 0.5) * CELL

    def free(self, c):
        return 0 <= c[0] < self.w and 0 <= c[1] < self.h and self.grid[c[1] * self.w + c[0]] != WALL

    def nearest_free(self, c, reach=12):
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
                    nd = d + COST[self.grid[n[1] * self.w + n[0]]] * (1.41 if dx and dy else 1.0)
                    if nd < dist.get(n, 1 << 30):
                        dist[n] = nd
                        heapq.heappush(q, (nd, n))
        self.routes[goal] = dist
        return dist

    def waypoint(self, x, y, goal, ahead=5):
        """Where to steer for, on the way to goal: a few cells down the
        route from (x, y). None when the goal cannot be reached from here."""
        dist = self.distances(goal)
        c = self.nearest_free(self.cell(x, y), 4)
        if c is None or c not in dist:
            return None
        for _ in range(ahead):
            best = min(((c[0] + dx, c[1] + dy) for dx in (-1, 0, 1) for dy in (-1, 0, 1)),
                       key=lambda n: dist.get(n, 1 << 30))
            if dist.get(best, 1 << 30) >= dist[c]:
                break
            c = best
        return self.centre(c)

    def route(self, x, y, goal, n=400):
        pts = [(x, y)]
        for _ in range(n):
            w = self.waypoint(pts[-1][0], pts[-1][1], goal, 1)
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
