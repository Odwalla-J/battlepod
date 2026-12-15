"""The pilots the operator seats. Until the Mech Bay server is built (design
step 5) they are the centre's own roster - the Mech Bay's, kept with the
Firestorm game (game/profiles/profiles.json) - read fresh each time.

Each pilot: {"id", "name", "garages": {game: primary seat settings}}. A
pilot's garage for a game (once the Mech Bay keeps them) fills the seat;
without one the seat's defaults stand, every field changeable.
"""
import json
import os

from ..common import conf


def roster_path():
    return os.path.join(conf.find_dir("game", "profiles"), "profiles.json")


def load():
    try:
        with open(roster_path(), encoding="utf-8") as f:
            raw = json.load(f)
    except (OSError, ValueError):
        return []
    out = []
    for p in raw if isinstance(raw, list) else []:
        if not isinstance(p, dict) or not p.get("name"):
            continue
        out.append({"id": p.get("id") or p["name"], "name": p["name"],
                    "garages": {g: v.get("primary") for g, v in (p.get("garages") or {}).items()
                                if isinstance(v, dict) and v.get("primary")}})
    out.sort(key=lambda p: p["name"].lower())
    return out
