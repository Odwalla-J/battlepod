"""Red Planet (VWE release 13.1.8) on battlepod's emulator, in TeslaTech: the
same pod, firmware and emulator as BattleTech 3.0 (hubgame.py), made a race
by the hub's settings - the racers' class, their start lines, the scoring
zones, the Director running R1_Red_Planet_1 and, with a time limit, the
finish (launcher/rp.py has the story of each). Score is the game's own (1000
to begin, less 500 a wreck, 500 a racer wrecked); the places are the race's,
taken at the finish."""
import os
import re

from .hubgame import HubGame, HubMatch

GAME_ID = "redplanet"
POD_VIEW = True         # the pilot's view to the spectator's screen (hubgame: --share-view)
FIRST_RACER = 131               # Vehicle_List's number for index 0, the Bug
NOT_RACERS = {170, 171}         # the Director and the Camera Positioner
DIRECTOR = ["--set-at", "0213BA74", "021FD602=00000013"]     # thing 9 a Director, as the race's pods have it


class RedPlanet(HubGame):
    GAME_ID = GAME_ID
    FOLDER = "redplanet"
    INI = "redplanet.ini"
    PORT = 5171
    BOT_NAMES = ["Rocket", "Comet", "Dusty", "Blaze", "Zoom", "Orbit", "Jet", "Nova"]

    @classmethod
    def tracks(cls):
        gf = cls.game_files()
        listed = [l.strip() for l in cls.read_list(os.path.join(gf, "Scenario_List")) if l.strip() and l.strip() != "-1"]
        try:
            files = sorted(n for n in os.listdir(os.path.join(gf, "Scenarios")) if not n.endswith(".rsrc"))
        except OSError:
            files = []
        names = [n for n in listed if n in files] + [n for n in files if n not in listed]
        return [(n, re.sub(r"([a-z'])([A-Z])", r"\1 \2", n)) for n in names]

    @classmethod
    def racers(cls):
        out = []
        for line in cls.read_list(os.path.join(cls.game_files(), "Vehicle_List")):
            m = re.match(r"^\s*(\d+)\s+(.+?)\s*$", line)
            if not m or int(m.group(1)) in NOT_RACERS or int(m.group(1)) < FIRST_RACER:
                continue
            out.append((str(int(m.group(1)) - FIRST_RACER), m.group(2)))
        return out

    # A racer's colour: the paint word of its 0xE4 (+0x4E), which the pod hands its model as var 1
    # (measured: --paint 1,5,9 came back as var 1 = 1, 5, 9 in the pods' display lists). The ROM's
    # names, in its order; 0 draws as red. The Dragon is the police's, blue whatever it is given.
    COLOURS = [("1", "Red"), ("2", "Green"), ("3", "Blue"), ("4", "Yellow"), ("5", "White"), ("6", "Pink"),
               ("7", "Purple"), ("8", "Gray"), ("9", "Aqua")]

    @classmethod
    def hub_args(cls, settings, seats, bots):
        n = max(1, len(cls.racers()))
        # The CPU racers: armed, of the same weight, when the pilots' racers
        # are (Chigger-Roach light, Vole-Gator medium, Ripper-Roadblock heavy;
        # the ROM's loadouts carry weapons from 7 to 18) - so they fight back;
        # else the first few, unarmed.
        # On a track with a ledge 20 m up to jump, which light racers cannot
        # (tools/rpdrive.py): the middle and the heavy ones - and only the
        # heavy where there is no good way round it.
        tall = {"SpiceRack": 11, "NobleTurn": 11, "KiwisKarma": 15, "RacersRun": 15}.get(settings.get("map"), 0)
        cpu = [str(i % n) for i in ((5, 6, 5, 6, 5, 6, 5, 6) if tall == 15 else (5, 2, 6, 3, 4, 5, 6, 2) if tall else (0, 2, 3, 4, 5, 6, 7, 1))]
        for lo in (7, 11, 15):
            if seats and str(seats[0]["vehicle"]).isdigit() and lo <= int(seats[0]["vehicle"]) < lo + 4 and lo + 3 < n:
                cpu = [str((max(lo, tall) if max(lo, tall) + 3 < n else lo) + (i % 4)) for i in range(8)]
        vehicles = [s["vehicle"] for s in seats] + cpu[:bots]
        paint = [str(s.get("color") or "1") for s in seats]
        paint += [str(c) for c in (2, 3, 4, 9, 6, 7, 5, 8)][:bots]                   # the CPU racers', each its own
        args = ["--scenario", settings.get("map") or "BrewersBane", "--vehicles", ",".join(vehicles),
                "--paint", ",".join(paint),
                "--pod-args", " ".join(DIRECTOR), "--range-near", "50", "--range", "450",
                "--rp-skill", settings.get("skill") if settings.get("skill") in ("1", "2", "3", "4") else "2"]
        env = {"HUB_OBJTYPE": "12", "HUB_Z_DROP": "1", "MAP_EXTRA": "4,14,15", "HUB_MISSION": "R1_Red_Planet_1",
               "HUB_MISSION_THING": "9", "HUB_DOOR_OWNER": "1"}
        minutes = float(settings.get("minutes") or 0)
        if minutes > 0:
            env.update(HUB_GAME_HUNDREDTHS=str(int(minutes * 6000)), HUB_EXIT_MISSION="rp1Exit")
            args += ["--seconds", str(int(minutes * 60) + 75)]       # the loading, and the finish after
        return args, env

    @classmethod
    def pod_extra_args(cls):
        return DIRECTOR

    @classmethod
    def standings(cls, state, seats):
        names = dict(cls.racers())
        rows = []
        for p in state.get("pods") or []:
            seat = seats[p["node"] - 1] if p.get("remote") and 1 <= p.get("node", 0) <= len(seats) else None
            rows.append({"pod": seat["pod"] if seat else "CPU", "pilot": seat["pilot"] if seat else p.get("name"),
                         "vehicle": names.get(str(p.get("vehicle")), "Racer %s" % p.get("vehicle")),
                         "score": int(p.get("score") or 0), "scored": int(p.get("zones") or 0),
                         "kills": int(p.get("kills") or 0), "deaths": int(p.get("deaths") or 0),
                         "dist": p.get("dist") or 0, "place": p.get("place"), "cpu": not seat})
        if state.get("finished") and all(r["place"] for r in rows):
            rows.sort(key=lambda r: r["place"])
        else:                           # as the game's HUD places racers: score, then zones, then distance
            rows.sort(key=lambda r: (-r["score"], -r["scored"], -r["dist"]))
            for i, r in enumerate(rows):
                r["place"] = i + 1
        return rows


def schema():
    tracks = RedPlanet.tracks()
    racers = RedPlanet.racers()
    return {
        "settings": [
            {"key": "map", "label": "Track", "type": "choice",
             "default": "BrewersBane" if any(t[0] == "BrewersBane" for t in tracks) else (tracks[0][0] if tracks else ""),
             "options": tracks},
            {"key": "minutes", "label": "Length", "type": "choice", "default": "5",
             "options": [(str(m), "%d minutes" % m) for m in (3, 5, 7, 10)]},
            {"key": "bots", "label": "CPU racers", "type": "choice", "default": "0",
             "options": [(str(n), "None" if not n else "%d" % n) for n in range(5)]},
            {"key": "skill", "label": "CPU skill", "type": "choice", "default": "2",
             "options": [("1", "Rookie"), ("2", "Regular"), ("3", "Veteran"), ("4", "Extreme")]},
        ],
        "seat": [
            {"key": "vehicle", "label": "Racer", "type": "choice", "default": "1", "options": racers},
            {"key": "color", "label": "Color", "type": "choice", "default": "1", "options": RedPlanet.COLOURS},
        ],
        "seat_defaults": [{"vehicle": v, "color": c} for v, c in (("1", "1"), ("0", "3"), ("2", "2"), ("3", "4"))],
        "scoreboard": {"score": "Score", "scored": "Zones", "kills": "Wrecked"},
        "name_len": RedPlanet.NAME_LEN,
    }


def describe_seat(seat):
    return {"vehicle": dict(RedPlanet.racers()).get(seat.get("vehicle"), seat.get("vehicle")),
            "colour": dict(RedPlanet.COLOURS).get(str(seat.get("color") or "1"), ""), "badge": ""}


def Match(settings, seats, on_change=None):
    return HubMatch(RedPlanet, settings, seats, on_change)


def pod_start(pod_settings, windowed, run=None):
    return RedPlanet.pod_start(pod_settings, windowed, run)
