#!/usr/bin/env python3
"""What the CPU racers have learned about a Red Planet track.

The route map (rpnav.py) is built from the models' boxes and is only as good
as they are: it misses bars, lips and ledges, so the racers drive under it
cautiously and a boost into something it does not know wrecks them. This is
the other half: what racing on the track has shown, kept from race to race.

The track is cut into 10 m cells. Every racer - the CPU's and the people's -
is watched as it goes:

  * a pass through a cell at some speed with no hit in the next 2 s is a
    clean pass: the cell counts it and keeps its three best clean speeds
  * a hit (the racer's score falls by 8 or more: the game's own bump cost)
    is charged to the cells of the last second, and the passes of the 1.5 s
    before it are not clean
  * a wreck (a fall of 300 or more) likewise, counted apart
  * a pass at boost speed (over 42 m/s) is a boost pass: clean or not

A cell's safe speed is the third best clean speed through it - so one lucky
pass proves nothing - and a run of cells is a proven straight when every one
of them has clean boost passes and no bad one. The hub's skill levels decide
how much of this a CPU racer may use (hub.py RP_SKILLS).

One JSON file a track: {"v": 2, "races": n, "cells": {"cx,cy": [passes,
[best speeds], hits, wrecks, boost clean, boost bad]}}. Written whole after
each race (a temporary file, then renamed), so a race killed half way leaves
the last good one.

usage: rplearn.py FILE.json        a summary of what a track's file holds
"""
import collections
import json
import math
import os
import sys

CELL = 10.0
BOOST_V = 42.0          # m/s: no racer goes this fast but boosting
CLEAN_AFTER = 2.0       # s with no hit after a pass: clean
TAINT = 1.5             # s before a hit whose passes are not clean
HIT = 8                 # score points: a bump
WRECK = 300


def cell_of(x, y):
    return int(math.floor(x / CELL)), int(math.floor(y / CELL))


class TrackLearn:
    def __init__(self, path):
        self.path = path
        self.cells = {}
        self.races = 0
        self.trails = {}            # racer -> deque of [t, cell, v]
        self.score = {}             # racer -> last score
        self.dirty = False
        try:
            with open(path, encoding="utf-8") as f:
                d = json.load(f)
            if d.get("v") == 2:         # (1: how the racers drove before rpdrive.py - no guide to now)
                self.races = int(d.get("races", 0))
                for k, c in d.get("cells", {}).items():
                    cx, cy = (int(a) for a in k.split(","))
                    self.cells[(cx, cy)] = [int(c[0]), [float(v) for v in c[1]][:3], int(c[2]), int(c[3]),
                                            int(c[4]), int(c[5])]
        except (OSError, ValueError, KeyError, IndexError, TypeError):
            pass

    def _c(self, key):
        c = self.cells.get(key)
        if c is None:
            c = self.cells[key] = [0, [], 0, 0, 0, 0]
        return c

    def observe(self, racer, t, x, y, v, score):
        """A racer's position, speed (m/s) and score, a few times a second."""
        key = cell_of(x, y)
        tr = self.trails.setdefault(racer, collections.deque())
        if not tr or tr[-1][1] != key or t - tr[-1][0] > 0.5:
            tr.append([t, key, v])
        else:
            tr[-1][2] = max(tr[-1][2], v)
        last = self.score.get(racer)
        self.score[racer] = score
        if last is not None and score < last - HIT:
            wreck = score < last - WRECK
            for s in tr:
                if t - s[0] <= 1.0:
                    c = self._c(s[1])
                    c[2] += 1
                    if wreck:
                        c[3] += 1
                if t - s[0] <= TAINT:
                    if s[2] > BOOST_V:
                        self._c(s[1])[5] += 1
                    s.append("taint")
            self.dirty = True
        while tr and t - tr[0][0] > CLEAN_AFTER:
            s = tr.popleft()
            if len(s) > 3:
                continue
            c = self._c(s[1])
            c[0] += 1
            c[1] = sorted(c[1] + [round(s[2], 1)], reverse=True)[:3]
            if s[2] > BOOST_V:
                c[4] += 1
            self.dirty = True

    def forget(self, racer):
        """A racer put back on the track: its trail is not a pass."""
        self.trails.pop(racer, None)
        self.score.pop(racer, None)

    # ------------------------------------------------------------ what it knows
    def safe_speed(self, key, min_passes=3):
        c = self.cells.get(key)
        if not c or c[0] < min_passes or len(c[1]) < 3:
            return None
        return c[1][2]

    def hazard(self, key):
        """Hits here, against clean passes: >0 when the hits are not swamped."""
        c = self.cells.get(key)
        if not c:
            return 0
        return c[2] if c[2] * 4 > c[0] else 0

    def caution(self):
        """{cell: share of full speed} where racers on the line of rpdrive.py
        keep getting hurt: some twice or more, and at least one in six."""
        out = {}
        for k, c in self.cells.items():
            if c[2] >= 2 and c[2] * 6 > c[0]:
                for dx in (-1, 0, 1):
                    for dy in (-1, 0, 1):
                        n = (k[0] + dx, k[1] + dy)
                        out[n] = min(out.get(n, 1.0), 1.0 - 0.3 * min(1.0, 2.0 * c[2] / (c[0] + c[2])))
        return out

    def boost_proven(self, keys, min_ok):
        for k in keys:
            c = self.cells.get(k)
            if not c or c[5] > 0 or c[4] < min_ok:
                return False
        return True

    def save(self):
        if not self.dirty:
            return
        self.races += 1
        d = {"v": 2, "races": self.races,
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
    t = TrackLearn(argv[1])
    cs = t.cells.values()
    known = [c for c in cs if c[0] >= 3 and len(c[1]) >= 3]
    print("%s: %d races, %d cells seen, %d with a safe speed (mean %.1f m/s), %d with hits, %d with wrecks, "
          "%d with clean boost passes, %d with bad ones" % (
              argv[1], t.races, len(t.cells), len(known),
              sum(c[1][2] for c in known) / max(1, len(known)), sum(1 for c in cs if c[2]),
              sum(1 for c in cs if c[3]), sum(1 for c in cs if c[4]), sum(1 for c in cs if c[5])))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
