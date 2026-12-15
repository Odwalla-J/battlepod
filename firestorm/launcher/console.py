"""console.py - the match console: what the operator sets up and launches, done on the console
itself through its own natives (the shim's src/conapi.c, "con ..." on the console's control port,
127.0.0.1:9101), never by clicking its screen.

  Catalog    the game modes (the console's custom rule sets), the maps each has (resource\\Missions\\
             *.nfo, in the console's own order), their thumbnails, the bot skills
  Match      a match: mode, map, options, and its line-up - pods with pilots from the roster (the
             Mech Bay's profiles.json), and bots, each with a 'Mech (random unless chosen)
  Console    runs it: the options and map set, a new setup, a player per line, load, launch -
             and reports the console's state (pods, mission) for the page

Standard library only (the launcher's Python has no PIL): the map thumbnails (.tga) are turned
into PNGs here.
"""
import json
import os
import random
import re
import socket
import struct
import threading
import time
import zlib

CON_PORT = 9101

# The console's game types (Content\GameTypes.h): its custom rule sets, as the operator knows them.
MODES = [
    # (rule set, name, short description, team game)
    (15, "Destruction", "Every pilot for themselves: the most kills wins.", False),
    (17, "Attrition", "Every pilot for themselves: points for damage dealt.", False),
    (16, "Team Destruction", "Teams: the most kills wins.", True),
    (18, "Team Attrition", "Teams: points for damage dealt.", True),
    (19, "Capture the Flag", "Teams: bring the enemy's flag home.", True),
    (20, "King of the Hill", "Hold the hill for the longest.", False),
    (21, "Team King of the Hill", "Teams: hold the hill for the longest.", True),
    (22, "Territories", "Teams: hold the most ground.", True),
    (23, "Steal the Bacon", "Teams: carry the prize to your base.", True),
    (24, "Capture Base", "Teams: take the enemy's base.", True),
    (28, "Siege Assault", "One team defends, one attacks.", True),
]
RULESET_NAME = {
    "CustomDestruction": 15, "CustomTeamDestruction": 16, "CustomAttrition": 17, "CustomTeamAttrition": 18,
    "CustomCaptureTheFlag": 19, "CustomKingOfTheHill": 20, "CustomTeamKingOfTheHill": 21,
    "CustomTerritories": 22, "CustomStealTheBacon": 23, "CustomCaptureBase": 24, "CustomDestroyObjective": 25,
    "CustomEscort": 26, "CustomSiegeAssault": 28,
}

# The bot skills: the console's line list after its pods (slot -k for the k-th).
BOTS = [(1, "Target Practice"), (2, "Rookie"), (3, "Regular"), (4, "Regular+"), (5, "Regular++"),
        (6, "Veteran"), (7, "Veteran+"), (8, "Expert"), (9, "Expert+")]
BOT_SKIN, BOT_DECAL = 36, 17           # the console's own for a free-for-all bot
TEAMS = ["Blue", "Red", "Yellow", "Green", "Purple", "Light Blue", "Orange", "Charcoal"]
TEAM_DECALS = [3, 4, 2, 5, 6, 9, 50, 10]   # the console's defaults (ConLobby.script team_decal)
MAX_PLAYERS = 16

# Mission options (NetParams.h): what the page offers, and the parameter each is.
OPTIONS = {
    "time_limit": 29, "night": 36, "weather": 38, "visibility": 39, "radar": 56,
    "heat": 6, "friendly_fire": 15, "splash": 12, "unlimited_ammo": 14,
}


class ConsoleError(Exception):
    pass


class Link:
    """The console's control port: one command, one answer."""

    def __init__(self, port=CON_PORT):
        self.port = port
        self.lock = threading.Lock()

    def ask(self, cmd, timeout=4.0):
        with self.lock:
            s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
            s.settimeout(timeout)
            try:
                s.sendto(("con " + cmd).encode("latin-1"), ("127.0.0.1", self.port))
                end = time.time() + timeout
                while time.time() < end:
                    data, _ = s.recvfrom(65535)
                    text = data.decode("latin-1")
                    if text.startswith("game ") or text.startswith("rio "):
                        continue
                    return text
            except (socket.timeout, OSError):
                pass
            finally:
                s.close()
        raise ConsoleError("the console does not answer (is it running?)")

    def state(self):
        r = self.ask("state")
        try:
            return json.loads(r)
        except ValueError:
            raise ConsoleError("the console answers, but its shim (ddraw.dll) has no match API - it is older "
                               "than 6 December. Start the console again from Play: the launcher updates it.")

    def num(self, cmd, timeout=4.0):
        """An answer ending in a number ("con load 0")."""
        r = self.ask(cmd, timeout)
        m = re.search(r"(-?\d+)\D*$", r)
        if not m:
            raise ConsoleError("the console said: %s" % r)
        return int(m.group(1))


# ---- the maps

def _read_nfo(path):
    with open(path, encoding="latin-1") as f:
        t = f.read()
    long_name = re.search(r"^\s*longname=(.*)$", t, re.M)
    types = [RULESET_NAME.get(m) for m in re.findall(r"^\s*type=\$\((\w+)\)", t, re.M)]
    # the scenarios: their names per rule set ("ScarabStronghold - Attrition" on the console)
    scen = {}
    for block in re.findall(r"\[server\](.*?)(?=\[server\]|\}|\Z)", t, re.S):
        rs = re.search(r"ruleset=\$\((\w+)\)", block)
        nm = re.search(r"^\s*name=(.*)$", block, re.M)
        if rs and nm and RULESET_NAME.get(rs.group(1)):
            scen.setdefault(RULESET_NAME[rs.group(1)], nm.group(1).strip())
    return (long_name.group(1).strip() if long_name else os.path.basename(path)[:-4]), set(t for t in types if t), scen


def maps(game):
    """[{file, name, modes: {rule set: scenario name}}] in the console's order (the .nfo files A-Z):
    a map's index for a rule set is its place among the maps that have that rule set."""
    d = os.path.join(game, "resource", "Missions")
    out = []
    if not os.path.isdir(d):
        return out
    for f in sorted((f for f in os.listdir(d) if f.lower().endswith(".nfo")), key=str.lower):
        try:
            name, types, scen = _read_nfo(os.path.join(d, f))
        except OSError:
            continue
        out.append({"file": f[:-4], "name": name, "modes": {t: scen.get(t, "") for t in sorted(types)}})
    return out


def map_index(game, rule_set, file):
    k = 0
    for m in maps(game):
        if rule_set in m["modes"]:
            if m["file"].lower() == file.lower():
                return k
            k += 1
    raise ConsoleError("%s has no %s" % (file, dict((r, n) for r, n, _, _ in MODES).get(rule_set, rule_set)))


def _tga_to_png(data):
    """An uncompressed or RLE true-colour TGA (24/32 bits) as PNG bytes."""
    idl, cmt, it, _, _, _, _, _, w, h, bpp, desc = struct.unpack_from("<BBBHHBHHHHBB", data, 0)
    if it not in (2, 10) or bpp not in (24, 32) or cmt:
        raise ValueError("not a true-colour TGA")
    n = bpp // 8
    p = 18 + idl
    px = bytearray()
    if it == 2:
        px = bytearray(data[p:p + w * h * n])
    else:
        while len(px) < w * h * n:
            c = data[p]; p += 1
            k = (c & 0x7F) + 1
            if c & 0x80:
                px += data[p:p + n] * k; p += n
            else:
                px += data[p:p + n * k]; p += n * k
    rows = [px[y * w * n:(y + 1) * w * n] for y in range(h)]
    if not desc & 0x20:
        rows.reverse()                  # (bottom-up by default)
    raw = bytearray()
    for r in rows:
        raw.append(0)
        for x in range(w):
            b, g, rr = r[x * n], r[x * n + 1], r[x * n + 2]
            raw += bytes((rr, g, b))
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body) & 0xFFFFFFFF)
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0)) +
            chunk(b"IDAT", zlib.compress(bytes(raw), 9)) + chunk(b"IEND", b""))


def thumbnail(game, file):
    """A map's thumbnail as PNG bytes (cached beside the profiles), or None."""
    d = os.path.join(game, "resource", "Missions")
    cache = os.path.join(game, "profiles", "console", "maps")
    out = os.path.join(cache, re.sub(r"[^A-Za-z0-9_-]", "", file) + ".png")
    if os.path.isfile(out):
        with open(out, "rb") as f:
            return f.read()
    cands = [file]
    try:
        name, _, _ = _read_nfo(os.path.join(d, file + ".nfo"))
        cands.append(name)
    except OSError:
        pass
    for c in cands:
        p = os.path.join(d, c + ".tga")
        if os.path.isfile(p):
            try:
                with open(p, "rb") as f:
                    png = _tga_to_png(f.read())
            except (OSError, ValueError, struct.error):
                return None
            os.makedirs(cache, exist_ok=True)
            with open(out, "wb") as f:
                f.write(png)
            return png
    return None


# ---- running a match

class Console:
    """The operator's match, run on the console. mech_table(): [(chassis, variant file or "")] in the
    console's order; seat(pod_ip, profile_id): the launcher's seating (so the pod's own shim agrees).
    game: the console's game folder, or a function giving it (the edition running: Ultimate's has its own
    missions, and a map's number is its place in that folder's list)."""

    def __init__(self, game, mech_table, seat=None, link=None):
        self._game = game
        self.mech_table = mech_table
        self.seat = seat
        self.link = link or Link()
        self.job = {"step": "idle", "error": "", "started": 0}
        self.lock = threading.Lock()

    @property
    def game(self):
        return self._game() if callable(self._game) else self._game

    def catalog(self):
        mp = maps(self.game)
        modes = []
        for rs, name, desc, team in MODES:
            n = sum(1 for m in mp if rs in m["modes"])
            if n:
                modes.append({"id": rs, "name": name, "desc": desc, "team": team, "maps": n})
        table = self.mech_table()
        return {"modes": modes, "maps": mp, "bots": [{"skill": k, "name": n} for k, n in BOTS],
                "teams": TEAMS, "max_players": MAX_PLAYERS,
                "mechs": [{"index": i, "chassis": c, "variant": v, "name": v or c} for i, (c, v) in enumerate(table)]}

    def random_mech(self, rng=random):
        """A bot's 'Mech: a chassis at random, then one of its variants or its stock at random."""
        table = self.mech_table()
        chassis = sorted({c for c, _ in table})
        c = rng.choice(chassis)
        mine = [i for i, (cc, _) in enumerate(table) if cc == c]
        return rng.choice(mine)

    def state(self):
        try:
            s = self.link.state()
            s["reachable"] = True
        except ConsoleError as e:
            s = {"reachable": False, "error": str(e), "pod": [], "players": [], "param": {}}
        with self.lock:
            s["job"] = dict(self.job)
        return s

    def _step(self, step, error=""):
        with self.lock:
            self.job["step"] = step
            self.job["error"] = error
            if step == "loading":
                self.job["started"] = time.time()

    def launch(self, match, load_only=False):
        """Start a match in the background: validated here, its progress in state()["job"]. load_only: set
        up and LOAD, then wait at "loaded" for launch_loaded() (the console's own LOAD, then LAUNCH)."""
        with self.lock:
            if self.job["step"] in ("setting up", "loading", "launching"):
                raise ConsoleError("a match is already starting")
        plan = self._plan(match)
        threading.Thread(target=self._run, args=(plan, load_only), daemon=True).start()
        return {"players": len(plan["lines"])}

    def launch_loaded(self):
        """LAUNCH the match LOADed (launch(..., load_only=True))."""
        with self.lock:
            if self.job["step"] != "loaded":
                raise ConsoleError("nothing is loaded: LOAD first")
            self.job["step"] = "launching"
        threading.Thread(target=self._launch, daemon=True).start()
        return {}

    def _plan(self, m):
        rule_set = int(m.get("mode") or 0)
        mode = next((x for x in MODES if x[0] == rule_set), None)
        if not mode:
            raise ConsoleError("choose a game mode")
        idx = map_index(self.game, rule_set, m.get("map") or "")
        table = self.mech_table()
        st = self.link.state()
        pods = st.get("pod", [])
        lines = []
        for ln in m.get("lines") or []:
            if ln.get("kind") == "camera":
                # the spectator camera: a station in the match with no 'Mech - CTCL_AddPlayer names a
                # player whose 'Mech is -1 "Camera Ship", and its station runs MW4 -ctcltype 3
                p = int(ln.get("pod"))
                if 0 <= p < len(pods):
                    lines.append({"slot": p, "mech": -1, "mech_name": "Camera Ship", "skin": 0, "decal": 0,
                                  "name": "Camera"})
                continue
            team = int(ln.get("team") or 0) % len(TEAMS)
            mech = ln.get("mech")
            mech = self.random_mech() if mech in (None, "", "random") else int(mech)
            if not 0 <= mech < len(table):
                raise ConsoleError("no 'Mech %s" % mech)
            c, v = table[mech]
            if ln.get("kind") == "pod":
                p = int(ln.get("pod"))
                if not 0 <= p < len(pods):
                    raise ConsoleError("no pod %d" % p)
                pd = pods[p]
                if not (pd.get("launcher") == 1 and pd.get("game_link") == 1 and pd.get("game_state") == 1):
                    raise ConsoleError("pod %s is not ready (not connected, or busy)" % pd.get("name"))
                name = (ln.get("pilot") or pd.get("name") or "")[:15]
                if mode[3]:
                    skin, decal = team, TEAM_DECALS[team]
                else:
                    skin, decal = max(0, int(ln.get("camo") or 1) - 1), max(0, int(ln.get("unit") or 1) - 1)
                lines.append({"slot": p, "mech": mech, "mech_name": v or c, "skin": skin, "decal": decal,
                              "name": name, "profile": ln.get("profile"), "pod": pd})
            else:
                skill = int(ln.get("skill") or 3)
                if not 1 <= skill <= 9:
                    raise ConsoleError("no bot skill %d" % skill)
                skin, decal = (team, TEAM_DECALS[team]) if mode[3] else (BOT_SKIN, BOT_DECAL)
                lines.append({"slot": -skill, "mech": mech, "mech_name": v or c, "skin": skin, "decal": decal,
                              "name": ""})
        if not any(l["slot"] >= 0 and l["mech"] >= 0 for l in lines):
            raise ConsoleError("put a pilot in at least one pod")
        if len(lines) > MAX_PLAYERS:
            raise ConsoleError("at most %d in a match" % MAX_PLAYERS)
        opts = {}
        for k, pid in OPTIONS.items():
            if k in (m.get("options") or {}):
                opts[pid] = int(m["options"][k])
        return {"rule_set": rule_set, "map": idx, "options": opts, "lines": lines,
                "print": 1 if (m.get("options") or {}).get("print", True) else 0,
                "review": 1 if (m.get("options") or {}).get("review", False) else 0}

    def _run(self, plan, load_only=False):
        L = self.link
        try:
            self._step("setting up")
            L.num("param 33 %d" % plan["rule_set"])
            L.num("map %d" % plan["map"])
            for pid, v in plan["options"].items():
                if pid == OPTIONS["night"]:
                    L.num("time %d" % v)        # (the option, and the shell's own time: as the console's screen)
                else:
                    L.num("param %d %d" % (pid, v))
            for ln in plan["lines"]:            # the pods' pilots seated, so the pods' own shims agree
                if ln["slot"] >= 0 and self.seat and ln.get("profile"):
                    try:
                        self.seat(ln["pod"], ln["profile"])
                    except Exception:
                        pass
            L.num("new %d %d" % (plan["print"], plan["review"]))
            for ln in plan["lines"]:
                L.ask("add %d %d %d %d %s|%s" % (ln["slot"], ln["mech"], ln["skin"], ln["decal"], ln["mech_name"], ln["name"]))
            self._step("loading")
            if L.num("load") != 0:
                raise ConsoleError("the console would not load")
            self._wait(3, 240, "loading")
        except ConsoleError as e:
            return self._step("failed", str(e))
        except Exception as e:                  # shown on the page, not lost
            return self._step("failed", "%s: %s" % (type(e).__name__, e))
        if load_only:
            self._step("loaded")                # the pods at their pre-match screens: LAUNCH next
            return
        self._step("launching")
        self._launch()

    def _launch(self):
        L = self.link
        try:
            if L.num("launch") != 0:
                raise ConsoleError("the console would not launch")
            self._wait(5, 120, "launching")
            self._step("running")
        except ConsoleError as e:
            self._step("failed", str(e))
        except Exception as e:
            self._step("failed", "%s: %s" % (type(e).__name__, e))

    def _wait(self, state, limit, what):
        end = time.time() + limit
        while time.time() < end:
            r = self.link.num("progress %d" % state)
            if r > 0:
                return
            if r < 0:
                raise ConsoleError("%s failed (%d)" % (what, r))
            time.sleep(1.5)
        raise ConsoleError("%s took too long" % what)

    def end(self):
        """End the mission on every pod in one - or, a match only LOADed, unload it (unload())."""
        with self.lock:
            loaded = self.job["step"] == "loaded"
        if loaded:
            return self.unload()
        st = self.link.state()
        n = 0
        for p in st.get("pod", []):
            if p.get("game_state") in (2, 3):
                self.link.num("order %d 1" % p["i"])
                n += 1
        self._step("idle")
        return {"ended": n}

    def unload(self):
        """A LOADed match taken off the pods. End Mission does nothing before LAUNCH, and the console's own
        Unload order (103) was "disabled for release"; its operator Kills the pod's game (order 0) and Loads
        it again (100): done here, then the pods waited for to be ready (about 7 s each)."""
        pods = [p["i"] for p in self.link.state().get("pod", []) if p.get("game_state") == 2]
        self._step("unloading")
        threading.Thread(target=self._unload, args=(pods,), daemon=True).start()
        return {"unloading": len(pods)}

    def _unload(self, pods):
        try:
            for i in pods:
                self.link.num("order %d 0" % i)
            end = time.time() + 60
            while time.time() < end and any(p.get("game_link") == 1 for p in self.link.state().get("pod", []) if p["i"] in pods):
                time.sleep(1)
            for i in pods:
                self.link.num("order %d 100" % i)
            end = time.time() + 120
            while time.time() < end:
                st = {p["i"]: p for p in self.link.state().get("pod", [])}
                if all(st.get(i, {}).get("game_link") == 1 and st.get(i, {}).get("game_state") == 1 for i in pods):
                    return self._step("idle")
                time.sleep(1.5)
            self._step("failed", "the pods did not come back after unloading: start them again from Play")
        except Exception as e:
            self._step("failed", "unloading: %s" % e)
