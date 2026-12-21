"""BattleTech 3.0 (VWE release 13.1.8) on battlepod's emulator, in TeslaTech:
a battle is the console's hub with each seated pod's cockpit joined to it
(hubgame.py). The maps and 'Mechs are the release's own (Game Files:
Scenarios, Vehicle_List). Score is 500 a kill, as Firestorm counts a
destroyed 'Mech; places go by kills."""
import os
import re

from .hubgame import HubGame, HubMatch

GAME_ID = "bt3"
POD_VIEW = True         # the pilot's view to the spectator's screen (hubgame: --share-view)
NOT_MECHS = {24, 170}           # the Drone and the Director
PAINTS = [("0", "Desert"), ("1", "Green"), ("2", "Black"), ("3", "White"), ("4", "Grey"), ("5", "Red")]
TRIMS = [("0", "Red trim"), ("1", "Green trim"), ("2", "Blue trim"), ("3", "Yellow trim"), ("4", "White trim"),
         ("5", "Black trim"), ("6", "Grey trim"), ("7", "Purple trim")]
BOT_MECHS = ["8", "12", "30", "34", "4", "26", "13", "8"]


class BT3(HubGame):
    GAME_ID = GAME_ID
    FOLDER = "battletech"
    INI = "battletech.ini"
    PORT = 5170
    BOT_NAMES = ["Wolf", "Raven", "Viper", "Hammer", "Ghost", "Talon", "Striker", "Nova"]

    @classmethod
    def maps(cls):
        try:
            names = sorted(n for n in os.listdir(os.path.join(cls.game_files(), "Scenarios")) if not n.endswith(".rsrc"))
        except OSError:
            return []
        out = []
        for n in names:
            m = re.match(r"^(.*?)-(\d+)$", n)
            out.append((n, (m.group(1) if m else n).replace("_", " ")))
        return out

    @classmethod
    def mechs(cls):
        out = []
        for line in cls.read_list(os.path.join(cls.game_files(), "Vehicle_List")):
            m = re.match(r"^\s*(\d+)\s+(.+?)\s*$", line)
            if not m or int(m.group(1)) in NOT_MECHS:
                continue
            code, _, name = m.group(2).partition("-")
            out.append((m.group(1), name or m.group(2)))
        return out

    @classmethod
    def hub_args(cls, settings, seats, bots):
        vehicles = [s["vehicle"] for s in seats] + BOT_MECHS[:bots]
        paint = [str(int(s.get("paint") or 0) * 10 + int(s.get("accent") or 0)) for s in seats]
        paint += [str((i + 1) % 8) for i in range(bots)]              # desert, each its own trim
        args = ["--scenario", settings.get("map") or "BadLands-16", "--env", str(int(settings.get("env") or 0)),
                "--vehicles", ",".join(vehicles), "--paint", ",".join(paint)]
        if settings.get("arena") == "1":
            args.append("--arena")
        if float(settings.get("respawn") or 0) > 0:
            args += ["--respawn", settings["respawn"]]
        args += ["--damage", str(float(settings.get("damage") or 2))]      # each hit's, times this
        args += ["--bot-skill", settings.get("skill") if settings.get("skill") in ("1", "2", "3") else "2"]
        if settings.get("heat") == "1":
            args.append("--heat")                                         # the game's own heat
        minutes = float(settings.get("minutes") or 0)
        if minutes > 0:
            args += ["--seconds", str(int(minutes * 60) + 20)]           # the drop takes a little
        return args, {}

    @classmethod
    def standings(cls, state, seats):
        names = dict(cls.mechs())
        rows = []
        for p in state.get("pods") or []:
            seat = seats[p["node"] - 1] if p.get("remote") and 1 <= p.get("node", 0) <= len(seats) else None
            rows.append({"pod": seat["pod"] if seat else "CPU", "pilot": seat["pilot"] if seat else p.get("name"),
                         "vehicle": names.get(str(p.get("vehicle")), "Mech %s" % p.get("vehicle")),
                         "kills": p.get("kills", 0), "deaths": p.get("deaths", 0),
                         "score": 500 * p.get("kills", 0), "cpu": not seat})
        rows.sort(key=lambda r: (-r["kills"], r["deaths"]))
        for i, r in enumerate(rows):
            r["place"] = 1 + sum(1 for o in rows if o["kills"] > r["kills"])
        return rows


def schema():
    maps = BT3.maps()
    mechs = BT3.mechs()
    return {
        "settings": [
            {"key": "map", "label": "Map", "type": "choice", "default": maps[0][0] if maps else "BadLands-16",
             "options": maps},
            {"key": "env", "label": "Time of day", "type": "choice", "default": "0",
             "options": [("0", "Day"), ("1", "Dusk"), ("2", "Night")]},
            {"key": "minutes", "label": "Length", "type": "choice", "default": "8",
             "options": [(str(m), "%d minutes" % m) for m in (5, 8, 10, 15, 20)]},
            {"key": "bots", "label": "CPU pilots", "type": "choice", "default": "0",
             "options": [(str(n), "None" if not n else "%d" % n) for n in range(5)]},
            {"key": "arena", "label": "Start", "type": "choice", "default": "1",
             "options": [("1", "In a ring on open ground"), ("0", "At the map's drop points")]},
            {"key": "respawn", "label": "A destroyed 'Mech", "type": "choice", "default": "10",
             "options": [("0", "Is out"), ("10", "Drops in again after 10 s"), ("20", "Drops in again after 20 s")]},
            {"key": "damage", "label": "Damage", "type": "choice", "default": "2",
             "options": [("1", "The game's own"), ("2", "Twice the game's"), ("3", "Three times")]},
            {"key": "skill", "label": "CPU pilots", "type": "choice", "default": "2",
             "options": [("1", "Rookies"), ("2", "Regulars"), ("3", "Veterans")]},
            {"key": "heat", "label": "Heat", "type": "choice", "default": "0",
             "options": [("0", "Off"), ("1", "On: overheating shuts a 'Mech down")]},
        ],
        "seat": [
            {"key": "vehicle", "label": "'Mech", "type": "choice", "default": mechs[0][0] if mechs else "0",
             "options": mechs},
            {"key": "paint", "label": "Paint", "type": "choice", "default": "0", "options": PAINTS},
            {"key": "accent", "label": "Trim", "type": "choice", "default": "0", "options": TRIMS},
        ],
        "seat_defaults": [{"accent": a} for a in ("0", "2", "3", "1")],
        "scoreboard": {"score": "Score", "kills": "Kills", "deaths": "Deaths"},
        "name_len": BT3.NAME_LEN,
    }


def describe_seat(seat):
    return {"vehicle": dict(BT3.mechs()).get(seat.get("vehicle"), seat.get("vehicle")),
            "colour": dict(PAINTS).get(seat.get("paint"), ""), "badge": dict(TRIMS).get(seat.get("accent"), "")}


def Match(settings, seats, on_change=None):
    return HubMatch(BT3, settings, seats, on_change)


def pod_start(pod_settings, windowed, run=None):
    return BT3.pod_start(pod_settings, windowed, run)
