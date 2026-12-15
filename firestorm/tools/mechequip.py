#!/usr/bin/env python3
"""mechequip: which 'Mechs carry jump jets, ECM, a Beagle probe, AMS or an IFF
jammer - read from the game's own data, for the Mech Bay.

A variant (resource\\Variants\\<name>.mw4) and a stock 'Mech (core.mw4's
mechs\\<chassis>\\<chassis>.subsystems) list their subsystems the same way: a
u16 count, then records, each a u32 length and at +0x10 the u32 class id its
object is made from. MW4.exe registers each class with its id beside its
name, so the ids say what a record is:

    0x44C JumpJet   0x486 ECM   0x487 Beagle   0x49F AMS   0x4C6 IFF_Jammer

(every 'Mech also has a Sensor 0x485, a SearchLight 0x4A9, an AdvancedGyro
0x4C7 and HeatSinks 0x49D; weapons are the 380-byte records). Variants are
keyed by their file name, as profiles\\mechs.json keys them ("Archer ARC-2R");
a stock 'Mech by its chassis ("Archer").

usage: mechequip.py <game dir> [out.json]     (default <game>\\profiles\\equipment.json)
"""
import json
import os
import re
import struct
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import mw4pack as P  # noqa: E402

EQUIPMENT = {0x44C: "Jump jets", 0x486: "ECM", 0x487: "Beagle probe", 0x49F: "AMS", 0x4C6: "IFF jammer"}


def records(data):
    n = struct.unpack_from("<H", data, 0)[0]
    at, out = 2, []
    for _ in range(n):
        if at + 20 > len(data):
            break
        length = struct.unpack_from("<I", data, at)[0]
        out.append(struct.unpack_from("<I", data, at + 16)[0])
        if not length:
            break
        at += length
    return out


def unpack(d):
    ents, start = P.entries(d)
    for name, size, stored, off in ents:
        raw = d[start + off:start + off + stored]
        yield name, raw if size == stored else P.lzw(raw, size)


def equipment(ids):
    return [EQUIPMENT[k] for k in sorted(EQUIPMENT, key=lambda k: list(EQUIPMENT).index(k)) if k in ids]


# the archive's folder for a chassis whose name it spells otherwise
FOLDERS = {"assassinii": "assassin2", "battlemasteriic": "battlemaster2c", "behemothii": "behemoth2",
           "blackhawk": "blackhawk", "blackknight": "blacknight", "hollanderii": "hollander"}


def norm(s):
    return re.sub(r"[^a-z0-9]", "", s.lower())


def main(argv):
    if len(argv) < 2:
        print(__doc__)
        return 2
    game = argv[1]
    out = argv[2] if len(argv) > 2 else os.path.join(game, "profiles", "equipment.json")
    res = os.path.join(game, "resource")
    result = {}
    vdir = os.path.join(res, "Variants")
    for f in sorted(os.listdir(vdir)):
        if not f.lower().endswith(".mw4"):
            continue
        with open(os.path.join(vdir, f), "rb") as fh:
            for name, data in unpack(fh.read()):
                if name.endswith("{Subsystem}"):
                    result[f[:-4]] = equipment(set(records(data)))
    # stock 'Mechs: matched to the catalog's chassis names
    try:
        with open(os.path.join(game, "profiles", "mechs.json"), encoding="utf-8") as fh:
            chassis = {FOLDERS.get(norm(v["chassis"]), norm(v["chassis"])): v["chassis"]
                       for v in json.load(fh).values() if not v.get("variant")}
    except (OSError, ValueError):
        chassis = {}
    with open(os.path.join(res, "core.mw4"), "rb") as fh:
        for name, data in unpack(fh.read()):
            m = re.match(r"mechs\\([^\\]+)\\[^\\]+\.subsystems$", name)    # (the Black Hawk's is nova.subsystems)
            if m and norm(m.group(1)) in chassis:
                result[chassis[norm(m.group(1))]] = equipment(set(records(data)))
    with open(out, "w", encoding="utf-8") as fh:
        json.dump(result, fh, indent=1, sort_keys=True)
    have = sum(1 for v in result.values() if v)
    print("%d 'Mechs (%d stock), %d with equipment -> %s" % (len(result), sum(1 for k in result if k in chassis.values()),
                                                           have, out))
    missing = sorted(set(chassis.values()) - set(result))
    if missing:
        print("stock 'Mechs not found:", ", ".join(missing))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv) or 0)
