#!/usr/bin/env python3
"""What the CPU pilots have learned about a BattleTech 3.0 map.

Kept from match to match, one JSON file a map (hub.py: battletech\\learn\\):

  * ranges: for each 'Mech (its vehicle number) the time its pilot spent at
    each distance from its target, in 20 m bands, and the hits it landed
    there - so the hits a second at each distance, and from that the
    distance its weapons do best at (best_range)
  * cells: the map in 20 m squares - hits dealt from it, hits taken in it,
    'Mechs destroyed in it; danger() says where 'Mechs keep dying

Every 'Mech is watched, the people's too: the hub tells it of each hit (an
0xEA report: who was hit, by whom), each 'Mech destroyed, and where every
'Mech is a few times a second.

usage: btlearn.py FILE.json      a summary of what a map's file holds
"""
import json
import math
import os
import sys

CELL = 20.0
BAND = 20.0
BANDS = 20                      # 0-400 m


def cell_of(x, y):
    return int(math.floor(x / CELL)), int(math.floor(y / CELL))


class MapLearn:
    def __init__(self, path):
        self.path = path
        self.matches = 0
        self.ranges = {}        # vehicle -> [[seconds, hits] per band]
        self.cells = {}         # (cx, cy) -> [dealt, taken, deaths]
        self.dirty = False
        try:
            with open(path, encoding="utf-8") as f:
                d = json.load(f)
            if d.get("v") == 1:
                self.matches = int(d.get("matches", 0))
                for k, r in d.get("ranges", {}).items():
                    self.ranges[int(k)] = [[float(a), int(b)] for a, b in r][:BANDS]
                for k, c in d.get("cells", {}).items():
                    cx, cy = (int(a) for a in k.split(","))
                    self.cells[(cx, cy)] = [int(c[0]), int(c[1]), int(c[2])]
        except (OSError, ValueError, KeyError, TypeError):
            pass

    def _r(self, vehicle):
        r = self.ranges.get(vehicle)
        if r is None:
            r = self.ranges[vehicle] = [[0.0, 0] for _ in range(BANDS)]
        return r

    def _c(self, key):
        c = self.cells.get(key)
        if c is None:
            c = self.cells[key] = [0, 0, 0]
        return c

    def engaged(self, vehicle, dist, seconds):
        """A pilot in this 'Mech spent `seconds` at `dist` from its target."""
        b = int(dist // BAND)
        if 0 <= b < BANDS:
            self._r(vehicle)[b][0] += seconds
            self.dirty = True

    def hit(self, vehicle, dist, at, victim_at):
        """This 'Mech, at `at`, hit one at `victim_at`, `dist` away."""
        b = int(dist // BAND)
        if vehicle is not None and 0 <= b < BANDS:
            self._r(vehicle)[b][1] += 1
        self._c(cell_of(*at))[0] += 1
        self._c(cell_of(*victim_at))[1] += 1
        self.dirty = True

    def death(self, at):
        self._c(cell_of(*at))[2] += 1
        self.dirty = True

    # ------------------------------------------------------------ what it knows
    def best_range(self, vehicle, min_seconds=20.0):
        """The middle of the band with the most hits a second, among bands
        it has spent enough time in; None until it knows."""
        r = self.ranges.get(vehicle)
        if not r:
            return None
        best, at = 0.0, None
        for b, (sec, hits) in enumerate(r):
            if sec >= min_seconds and b >= 2:           # (not closer than 40 m)
                rate = hits / sec
                if rate > best:
                    best, at = rate, (b + 0.5) * BAND
        return at

    def danger(self, key):
        """Deaths here, if they are not swamped by the fighting done here."""
        c = self.cells.get(key)
        if not c:
            return 0
        return c[2] if c[2] * 10 > c[0] else 0

    def save(self):
        if not self.dirty:
            return
        self.matches += 1
        d = {"v": 1, "matches": self.matches,
             "ranges": {str(k): [[round(a, 1), b] for a, b in r] for k, r in self.ranges.items()},
             "cells": {"%d,%d" % k: c for k, c in self.cells.items()}}
        os.makedirs(os.path.dirname(self.path) or ".", exist_ok=True)
        tmp = self.path + ".new"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(d, f, separators=(",", ":"))
        os.replace(tmp, self.path)
        self.dirty = False


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    m = MapLearn(argv[1])
    print("%s: %d matches, %d 'Mechs, %d cells (%d with deaths)" % (
        argv[1], m.matches, len(m.ranges), len(m.cells), sum(1 for c in m.cells.values() if c[2])))
    for v, r in sorted(m.ranges.items()):
        print("  'Mech %d: best range %s; %s" % (v, m.best_range(v), " ".join(
            "%d:%.0fs/%d" % (b * BAND, s, h) for b, (s, h) in enumerate(r) if s >= 1)))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
