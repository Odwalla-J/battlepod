#!/usr/bin/env python3
"""Turn a scenario file into the packets the console would send to build it.

The console's log starts a game with "Reset world", "Creating vehicles" and
"Downloading Map", and the pod receives all three through one message: `0xE4`
in the game's byte-0 table, whose handler at `0x0213CF5E` switches on the class
at packet `+0x0E` (class -1 resets the arena) and writes the thing it builds
into the arena slot named by `+0x12`. The fields each class reads, from its arm
and the initialiser it calls:

    +0x08  word   owner
    +0x0A  long   OR'd into Thing_Flags
    +0x0E  long   class
    +0x12  long   thing number, the arena slot
    +0x16  float  x        +0x1A  float  y        +0x1E  float  z
    +0x22  long   shape: a type 1 model id

    class 2   +0x26 long, +0x2A scale, +0x2E heading   (0x02115BE6)
    class 3   +0x26 scale, +0x2A heading               (0x0214BF0E)
    class 6   +0x2A heading                            (0x0212BBDE)

A scenario line is `class shape x y z heading scale` and then one integer for
classes 3 and 6, two for class 2. Where those trailing integers go is a guess:
the last one is sent as the flags, and class 2's first as its +0x26 long.

usage: mapsend.py <scenario> [--first N] [--range R] [--limit N]
         [--near X Y RADIUS]

Prints one packet per line, hex, for battlepod's --packet-file: an 0xE5 that
gives the pod a visibility range of R (default 500) in each half, then one
0xE4 per map object numbered from N (default 11 - things 1 to 10 are the
vehicles in the console's log). --near keeps only objects within RADIUS of
(X, Y), which keeps a run short.
"""
import os
import struct
import sys

GROUND, TERRAIN_A, TERRAIN_B = 2, 3, 6


def objects(path):
    """Yield (class, shape, x, y, z, heading, scale, extras) for each object."""
    text = open(path, "rb").read().decode("mac-roman", "replace")
    for line in text.replace("\r", "\n").split("\n"):
        f = line.split()
        if len(f) < 8:
            continue
        try:
            cls = int(f[0])
        except ValueError:
            continue
        if cls not in (GROUND, TERRAIN_A, TERRAIN_B) + tuple(int(c) for c in __import__('os').environ.get('MAP_EXTRA', '').split(',') if c):
            continue
        try:
            extras = [float(v) for v in f[7:]]
        except ValueError:
            continue        # (a damaged line - one track has one)
        yield (cls, int(f[1]), float(f[2]), float(f[3]), float(f[4]),
               float(f[5]), float(f[6]), extras)


def packet(op, length, fields):
    b = bytearray(length)
    b[0] = op
    for off, fmt, val in fields:
        struct.pack_into(fmt, b, off, val)
    return " ".join("%02X" % x for x in b)


def welcome(visibility, env=0):
    """+0x40 is the environment the world reset picks: 0 day, 1 dusk, 2 night
    (RENDERING.md, *The sky*)."""
    return packet(0xE5, 0x60, [(0x3C, ">l", 600000),
                               (0x40, ">l", env),
                               (0x44, ">l", visibility),
                               (0x48, ">l", visibility)])


def reset_world():
    """The console's "Reset world": an 0xE4 of class -1, sent after the welcome
    and before any vehicle. Its arm (0x0213CF72) clears the game's state and
    picks the environment - sky, haze, light - from the table at 0x02179A10
    (or 0x02179B9C under a 600 range), indexed by the welcome's +0x40. Without
    it the pod keeps the one it boots with, 2: night."""
    return packet(0xE4, 0x40, [(0x0E, ">l", -1)])


def create(thing, cls, shape, x, y, z, heading, scale, extras):
    extras = list(extras)
    # (MAP_GLOBAL: flag 0x4000 on a class 3 piece - its creation, 0x0213DD54,
    # then leaves it out of the map's grid (0x0215B496). Research.)
    glob = 0x4000 if (cls == TERRAIN_A and os.environ.get("MAP_GLOBAL")) else 0
    f = [(0x0A, ">l", (int(extras[-1]) if extras else 0) | glob),
         (0x0E, ">l", cls), (0x12, ">l", thing),
         (0x16, ">f", x), (0x1A, ">f", y), (0x1E, ">f", z),
         (0x22, ">l", shape)]
    if cls == GROUND:
        f += [(0x26, ">l", int(extras[0]) if len(extras) > 1 else 0),
              (0x2A, ">f", scale), (0x2E, ">f", heading)]
    elif cls == 15:
        # Red Planet's scoring zone: built as a class 3 is (0x0213DC68 calls
        # its constructor), then +0x2E..+0x3A filed - from the line's
        # "flags, 0, 0, zone, radius": the zone number and its radius last.
        f[0] = (0x0A, ">l", int(extras[0]) if extras else 0)
        e = [int(v) for v in (extras[1:] + [0, 0, 0, 0])[:4]]
        f += [(0x26, ">f", scale), (0x2A, ">f", heading),
              (0x2E, ">l", e[0]), (0x32, ">l", e[1]), (0x36, ">l", e[2]), (0x3A, ">l", e[3])]
    elif cls == 14:
        # Red Planet's other structures (shape 59, a 140 x 60 x 100 block):
        # 0x0213DA82 hands its constructor (0x02120326) the flags, +0x36,
        # the shape, scale, heading, place, two values at +0x2E/+0x32 the
        # lines give as decimals, and +0x3A/+0x3E. A line "flags, a, b.b,
        # c.c, d, e" fills them in that order.
        e = (extras + [0] * 6)[:6]
        f[0] = (0x0A, ">l", int(e[0]))
        # It is a door (the constructor's two thin slabs across the way):
        # +0x2E/+0x32 the seconds it waits, least and most, +0x3A its flags
        # (bit 0: it starts open), +0x3E its place in its chain. Only the
        # pod that owns it (the packet's +8: the console's, 0100, owned by
        # none of them) runs its timer, and a door that starts shut stays a
        # wall - the racers crashed into them. Every track's say "shut, 0 to
        # 0 seconds": they open and shut without a pause, ten seconds each
        # way. With HUB_DOOR_OWNER (the launcher: pod 1) that pod runs them
        # and its DC messages move them on the others; without, they stand
        # open.
        f += [(0x26, ">f", scale), (0x2A, ">f", heading), (0x36, ">l", int(e[1])),
              (0x2E, ">f", float(e[2])), (0x32, ">f", float(e[3])),
              (0x3A, ">l", int(e[4]) | (0 if os.environ.get("HUB_DOOR_OWNER") else 1)), (0x3E, ">l", int(e[5]))]
        return packet(0xE4, 0x60, f)
    elif cls == 4:
        # A light (shape -2). 0x0213DE52 hands its constructor (0x0212C802)
        # +0x22 type, +0x26 mask, +0x2A..+0x32 colour, +0x36 heading, +0x3A
        # pitch, the place, +0x3E/+0x42 two ranges and +0x46/+0x4A two cone
        # angles - the order 0x02115EDC builds the default lights in (type 0
        # ambient, 1 sun; the tracks add 3 spot and 4 point). A line gives
        # "flags, type, mask, r, g, b, -, pitch, range, range, cone, cone".
        e = (extras + [0] * 12)[:12]
        f = f[:-1] + [(0x22, ">l", int(e[1])), (0x26, ">l", int(e[2])),
                      (0x2A, ">f", e[3]), (0x2E, ">f", e[4]), (0x32, ">f", e[5]),
                      (0x36, ">f", heading + e[6]), (0x3A, ">f", e[7]),
                      (0x3E, ">f", e[8]), (0x42, ">f", e[9]),
                      (0x46, ">f", e[10]), (0x4A, ">f", e[11])]
        f[0] = (0x0A, ">l", int(e[0]))
        return packet(0xE4, 0x60, f)
    elif cls == TERRAIN_A:
        f += [(0x26, ">f", scale), (0x2A, ">f", heading)]
    else:
        f += [(0x2A, ">f", heading)]
    return packet(0xE4, 0x40, f)


def selftest():
    p = create(20, 3, 132, 8000.0, 8060.0, 0.0, 180.0, 1.0, [8]).split()
    assert p[0] == "E4" and len(p) == 0x40
    assert p[0x0E:0x12] == ["00", "00", "00", "03"]
    assert p[0x12:0x16] == ["00", "00", "00", "14"]
    assert p[0x16:0x1A] == ["45", "FA", "00", "00"]
    assert p[0x22:0x26] == ["00", "00", "00", "84"]
    assert p[0x26:0x2A] == ["3F", "80", "00", "00"]      # scale
    assert p[0x2A:0x2E] == ["43", "34", "00", "00"]      # heading 180
    r = reset_world().split()
    assert r[0] == "E4" and r[0x0E:0x12] == ["FF", "FF", "FF", "FF"]
    w = welcome(500).split()
    assert w[0x44:0x48] == ["00", "00", "01", "F4"]
    print("mapsend selftest OK")


def main(argv):
    if len(argv) > 1 and argv[1] == "--selftest":
        selftest()
        return 0
    if len(argv) < 2:
        print(__doc__)
        return 1
    first, visibility, limit, near, env = 11, 500, None, None, 0
    i = 2
    while i < len(argv):
        if argv[i] == "--first":
            first = int(argv[i + 1]); i += 2
        elif argv[i] == "--range":
            visibility = int(argv[i + 1]); i += 2
        elif argv[i] == "--env":
            env = int(argv[i + 1]); i += 2
        elif argv[i] == "--limit":
            limit = int(argv[i + 1]); i += 2
        elif argv[i] == "--near":
            near = tuple(float(v) for v in argv[i + 1:i + 4]); i += 4
        else:
            print("unknown option %s" % argv[i], file=sys.stderr)
            return 1
    print("# " + argv[1].replace("\\", "/").split("/")[-1])
    print(welcome(visibility, env))
    print(reset_world())
    thing = first
    for o in objects(argv[1]):
        if near and (o[2] - near[0]) ** 2 + (o[3] - near[1]) ** 2 > near[2] ** 2:
            continue
        if limit is not None and thing - first >= limit:
            break
        print(create(thing, *o))
        thing += 1
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
