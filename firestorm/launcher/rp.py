#!/usr/bin/env python3
"""Red Planet, for the launcher: VWE's hover-racing game (release 13.1.8) on
the same pod, the same firmware and the same emulator as BattleTech 3.0 -
bt3.py's battles, with the differences that make it Red Planet.

The ROM carries both titles (battlepod docs/GAMES.md) and becomes Red Planet
when the vehicles it is given are racers: class 12 in the 0xE4 that builds
them, where a Mech is class 1. The hub (redplanet\\tools\\hub.py) does that
when HUB_OBJTYPE=12, and also: starts each racer on its track's own start
line at its own height (HUB_Z_DROP), reads Red Planet's 0xDD position
broadcast, and gives the CPU racers the scoring zones to drive at, after
sweeping their controls once - a racer calibrates its axes from what it has
seen (0x02154336).

Where things are, as for 3.0:

    <copy>\\redplanet\\
        cockpit.exe, battlepod.exe, SDL3.dll, tools\\hub.py ..., Game Files\\,
        redplanet.ini, logs\\

A vehicle is the index into the release's Vehicle_List (Bug 0, Speck 1 ...
Quark 21), not the list's own number (131 ...): an index past the racers
stops the pod's boot.
"""
import os
import re
import subprocess
import time
import sys

import bt3

HERE = os.path.dirname(os.path.abspath(__file__))
HUB_PORT = 5171                 # (3.0's is 5170: the two never share a hub)
FIRST_RACER = 131               # Vehicle_List's number for index 0, the Bug
NOT_RACERS = {170, 171}         # the Director and the Camera Positioner
GAME = "Red Planet"
BOT_NAMES = ["Rocket", "Comet", "Dusty", "Blaze", "Zoom", "Orbit", "Jet", "Nova"]

BATTLE = [("scenario", "BrewersBane"), ("vehicle", "1"), ("pilot", "Pilot"), ("bots", "3"),
          ("opponents", "0,2,3,4,5,6,7"), ("minutes", "0"), ("remote", "0"),
          ("remote_names", "Guest2,Guest3,Guest4"), ("remote_vehicles", "0,2,3"),
          ("join_host", ""), ("join_seat", "2"), ("local", "1"),
          # (the racer's control mode, pressed as it is built: basic holds its
          # nose level and ignores the stick's fore and aft; standard pitches
          # it on the stick; veteran steers on the pedals; master)
          ("mode", "standard"), ("rp_skill", "2")]
SETTINGS = bt3.SETTINGS + [("sound", "enabled", "1"), ("sound", "volume", "80"),
                           # Red Planet's own: the stick's fore and aft (A3), and
                           # its racer's reverse and three views
                           ("joy", "stick_y", "Firestorm Stick.Y"), ("joy", "stick_y_invert", "0"),
                           ("joy", "reverse", ""), ("joy", "view1", ""), ("joy", "view2", ""),
                           ("joy", "view3", "")]


def find_home():
    packaged = os.path.normpath(os.path.join(HERE, "..", "redplanet"))
    if os.path.isfile(os.path.join(packaged, "cockpit.exe")) and os.path.isfile(os.path.join(packaged, "tools", "hub.py")):
        return packaged, packaged, os.path.join(packaged, "tools"), packaged
    return None


# Tracks with a ledge 20 m up to jump, which the light racers cannot, and on two
# not the medium ones either (tools/rpdrive.py): the first armed one that can.
TALL = {"SpiceRack": 11, "NobleTurn": 11, "KiwisKarma": 15, "RacersRun": 15}


def cpu_racers(me, nveh, track=""):
    """The CPU racers' vehicles when none are chosen: armed ones of the same
    weight as the pilot's if the pilot's is armed - Chigger to Roach light,
    Vole to Gator medium, Ripper to Roadblock heavy (the ROM's loadouts carry
    rivet guns, charges and drills from 7 to 18) - so they fight back; else
    the first few, unarmed, as before. On a TALL track none too light for it."""
    v = int(me) if str(me).isdigit() else 1
    for lo in (7, 11, 15):
        if lo <= v < lo + 4 and lo + 3 < nveh:
            lo = lo if max(lo, TALL.get(track, 0)) + 3 >= nveh else max(lo, TALL.get(track, 0))
            tier = [str(x) for x in range(lo, lo + 4) if str(x) != str(v)] + [str(v)]
            return [tier[i % len(tier)] for i in range(8)]
    return [str(i % nveh) for i in ((5, 6) * 4 if TALL.get(track) == 15 else (5, 2, 6, 3, 4, 5, 6, 2) if track in TALL else range(8))]


class RP(bt3.BT3):
    def __init__(self, project=None):
        super().__init__(project)
        self.home = find_home()

    def ini_path(self):
        return os.path.join(self.home[3], "redplanet.ini")

    @staticmethod
    def is_game_files(p):
        if not bt3.BT3.is_game_files(p):
            return False
        try:
            names = {n.lower() for n in os.listdir(os.path.join(p, "Cockpit Software"))}
        except OSError:
            return False
        return "red_planet_ti_res" in names

    # ---- what the release offers
    def scenarios(self, gf):
        """The release's Scenario_List, in its order, and any track in the
        folder it leaves out (NobleTurn)."""
        listed = []
        try:
            text = open(os.path.join(gf, "Scenario_List"), "rb").read().decode("mac-roman", "replace")
            listed = [l.strip() for l in text.replace("\r", "\n").split("\n") if l.strip() and l.strip() != "-1"]
        except OSError:
            pass
        try:
            files = sorted(n for n in os.listdir(os.path.join(gf, "Scenarios")) if not n.endswith(".rsrc"))
        except OSError:
            files = []
        names = [n for n in listed if n in files] + [n for n in files if n not in listed]
        return [{"file": n, "name": re.sub(r"([a-z'])([A-Z])", r"\1 \2", n), "pods": None} for n in names]

    def vehicles(self, gf):
        out = []
        try:
            text = open(os.path.join(gf, "Vehicle_List"), "rb").read().decode("mac-roman", "replace")
        except OSError:
            return out
        for line in text.replace("\r", "\n").split("\n"):
            m = re.match(r"^\s*(\d+)\s+(.+?)\s*$", line)
            if not m or int(m.group(1)) in NOT_RACERS or int(m.group(1)) < FIRST_RACER:
                continue
            out.append({"id": int(m.group(1)) - FIRST_RACER, "code": "", "name": m.group(2), "chassis": m.group(2)})
        return out

    # ---- settings
    def settings(self):
        ini = self.ini()
        s = {"%s.%s" % (sec, key): ini.get(sec, key, d) for sec, key, d in SETTINGS}
        s.update({"game.%s" % k: ini.get("game", k, d) for k, d in BATTLE})
        return s

    def save(self, body):
        ini = self.ini()
        known = {"%s.%s" % (sec, key) for sec, key, _ in SETTINGS} | {"game.%s" % k for k, _ in BATTLE} | {"game.files"}
        for k, v in body.items():
            if k not in known:
                continue
            sec, key = k.split(".", 1)
            v = ("%s" % v).strip() if v is not None else ""
            if k == "game.files" and v and not self.is_game_files(v):
                raise ValueError("%s is not Red Planet's Game Files folder" % v)
            if k == "game.pilot":
                v = re.sub(r"[^ -~]", "", v)[:8]
            if k == "game.remote_names":
                v = ",".join(re.sub(r"[^ -~]", "", n).replace(",", "")[:8] for n in v.split(","))
            ini.set(sec, key, v if v != "" else None)
        ini.set("view", "title", "Red Planet")
        ini.set("radar", "title", "Red Planet - radar")
        ini.save()

    # ---- running
    def start(self, body, human_args="", pods=None):
        if not self.available:
            raise ValueError("Red Planet is not with this launcher (no redplanet folder beside it)")
        for f in ("cockpit.exe", "battlepod.exe"):
            if not os.path.isfile(os.path.join(self.home[1], f)):
                raise ValueError("%s is missing from %s" % (f, self.home[1]))
        if body:
            self.save(body)
        ini = self.ini()
        for sec, key, d in SETTINGS:
            if d != "" and ini.get(sec, key) is None:
                ini.set(sec, key, d)
        # The controls are Red Planet's own (its page's Controls card); a
        # binding it has never had is taken from 3.0's, the same pod and stick.
        b = bt3.find_home()
        if b:
            bini = bt3.Ini(os.path.join(b[3], "battletech.ini"))
            for sec, key, d in bt3.SETTINGS:
                if sec == "joy" and ini.get(sec, key) is None and bini.get(sec, key) is not None:
                    ini.set(sec, key, bini.get(sec, key))
        ini.save()
        gf = self.game_files()
        if not self.is_game_files(gf):
            raise ValueError("where is Red Planet's Game Files folder? Set it on the Red Planet page")
        s = self.settings()
        self.stop()
        os.makedirs(self.logs(), exist_ok=True)
        try:
            os.remove(self.state_path())
        except OSError:
            pass
        nveh = max(1, len(self.vehicles(gf)))
        ok = lambda v: v.strip().isdigit() and int(v) < nveh
        local = s["game.local"] != "0" or pods is None
        remote = max(0, min(3, int(s["game.remote"] or 0))) if pods is None else min(len(pods), 8 - local)
        bots = max(0, min(8 - local - remote, int(s["game.bots"] or 0)))
        if not local and not remote:
            raise ValueError("no pod is in service, and this PC has no cockpit: put a pod in service (Play, Pods)")
        opp = [v.strip() for v in (s["game.opponents"] or "").split(",") if ok(v)]
        rv = [v.strip() for v in (s["game.remote_vehicles"] or "").split(",") if ok(v)]
        rn = [n for n in (s["game.remote_names"] or "").split(",")]
        if pods is not None:
            rn = [re.sub(r"[^ -~]", "", p.get("pilot") or p.get("name") or "").replace(",", "")[:8] for p in pods]
        me = s["game.vehicle"] if ok(s["game.vehicle"] or "") else "1"
        vehicles = [me] + (rv + ["0", "2", "3"])[:remote] + (opp + cpu_racers(me, nveh, s["game.scenario"] or ""))[:bots]
        names = ([s["game.pilot"] or "Pilot"] + [(rn[i] if i < len(rn) and rn[i] else "Guest%d" % (i + 2))
                                                 for i in range(remote)] + BOT_NAMES[:bots])
        if not local:
            vehicles, names = vehicles[1:], names[1:]
        self.seats = [i + 1 + local for i in range(remote)]
        argv = [sys.executable, os.path.join(self.home[2], "hub.py")] + (["--human"] if local else []) + [
                "--bots", str(bots), "--scenario", s["game.scenario"] or "BrewersBane",
                "--vehicles", ",".join(vehicles), "--names", ",".join(names),
                "--state", self.state_path(), "--bin", self.home[1], "--logs", self.logs(), "--port", str(HUB_PORT)]
        if human_args:
            argv += ["--human-args", human_args]
        if remote:
            argv += ["--remote", str(remote), "--listen", "0.0.0.0"]
        if pods is not None:
            argv.append("--end-remote")
        # The race as a centre ran it: the scoring zones in the world (class
        # 15), the Director (thing 9, made class 19 as the 0xED handler
        # reads it) running R1_Red_Planet_1, and - with a time limit - the
        # game time in the welcome and the Director's rp1Exit when it runs
        # out, the places taken then (the game's score, as its HUD places
        # racers; zones passed, then distance, break a tie).
        argv += ["--pod-args", "--set-at 0213BA74 021FD602=00000013"]
        # The console's own view (its Game_Setup: 50 450): a dusty haze
        # from 50 m that hides all by 450, the pod drawing to about 600 -
        # nothing appears out of thin air - and, under a 600 range, Red
        # Planet's light (the pod's second environment table).
        argv += ["--range-near", "50", "--range", "450"]
        argv += ["--rp-skill", s["game.rp_skill"] if s["game.rp_skill"] in ("1", "2", "3", "4") else "2"]
        env = dict(os.environ, VWE_GAME_FILES=gf, BATTLEPOD_INI=self.ini_path(), PYTHONUNBUFFERED="1",
                   HUB_OBJTYPE="12", HUB_Z_DROP="1", MAP_EXTRA="4,14,15",
                   HUB_MISSION="R1_Red_Planet_1", HUB_MISSION_THING="9",
                   # (the doors are pod 1's: it runs their timers, and they open and
                   # shut for every racer as the tracks have them)
                   HUB_DOOR_OWNER="1")
        for k in ("HUB_STEERTEST", "HUB_PKTLOG", "HUB_GAME_HUNDREDTHS", "HUB_EXIT_MISSION", "HUB_TEARDOWN"):
            env.pop(k, None)
        minutes = float(s["game.minutes"] or 0)
        if minutes > 0:
            env.update(HUB_GAME_HUNDREDTHS=str(int(minutes * 6000)), HUB_EXIT_MISSION="rp1Exit")
            argv += ["--seconds", str(int(minutes * 60) + 75)]     # the loading, and the finish after
        log = open(os.path.join(self.logs(), "hub.log"), "w")
        self.proc = subprocess.Popen(argv, cwd=self.home[0], env=env, stdout=log, stderr=subprocess.STDOUT,
                                     stdin=subprocess.DEVNULL, creationflags=0x08000000 | 0x00000200)
        log.close()
        track = re.sub(r"([a-z'])([A-Z])", r"\1 \2", s["game.scenario"] or "BrewersBane")
        if not local:
            return "Starting the race on %s: %s in the pods, %d CPU racer%s." % (
                track, ", ".join(names[:remote]), bots, "" if bots == 1 else "s")
        msg = ("Starting %s on %s against %d CPU racer%s: the cockpit opens in a few seconds and the track appears "
               "about half a minute later, once the pod has loaded (click its window if the keys do nothing)." % (
                   names[0], track, bots, "" if bots == 1 else "s"))
        if pods:
            msg += " The pods join in seats %s." % ", ".join(map(str, self.seats))
        elif remote:
            msg += " Seats %s wait for the other PCs: Join, this PC's address, that seat." % ", ".join(
                str(n) for n in range(2, 2 + remote))
        return msg

    def stop(self):
        """Stop the race - its cockpit first, so the hub finishes it as it
        stands (places, the careers) and closes the pods itself; then
        whatever is left, forced, as 3.0's stop does."""
        hub_running = self.proc is not None and self.proc.poll() is None
        if hub_running:
            ps = ("Get-CimInstance Win32_Process -Filter \"Name='cockpit.exe'\" | Where-Object { "
                  "$_.CommandLine -match '--net 127[.]' } | Select-Object -ExpandProperty ProcessId")
            try:
                out = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True,
                                     timeout=15, creationflags=0x08000000).stdout.split()
            except (OSError, subprocess.TimeoutExpired):
                out = []
            if out:
                subprocess.run(["taskkill", "/F"] + sum([["/PID", q] for q in out], []),
                               capture_output=True, creationflags=0x08000000)
                try:
                    self.proc.wait(20)
                except subprocess.TimeoutExpired:
                    pass
        super().stop()

    def join(self, body):
        if not self.available:
            raise ValueError("Red Planet is not with this launcher")
        if body:
            self.save(body)
        s = self.settings()
        host, seat = (s["game.join_host"] or "").strip(), int(s["game.join_seat"] or 2)
        if not re.match(r"^[0-9A-Za-z.-]+$", host):
            raise ValueError("which PC runs the race? Its address, as its launcher's This PC tab shows it")
        if not 1 <= seat <= 8:
            raise ValueError("a seat from 1 to 8")
        gf = self.game_files()
        if not self.is_game_files(gf):
            raise ValueError("where is Red Planet's Game Files folder? Set it on this page")
        sys.path.insert(0, self.home[2])
        import hub
        if self.joined and self.joined.poll() is None:
            self.joined.kill()
        os.makedirs(self.logs(), exist_ok=True)
        argv = [os.path.join(self.home[1], "cockpit.exe"), os.path.join(gf, "Full_Load_3_0")] + hub.POD_ARGS + [
            "--net", "%s:%d" % (host, HUB_PORT), "--net-node", str(seat), "--live-pod",
            # (thing 9 a Director, as the race's own pods have it: the
            # script the race runs is sent to it)
            "--set-at", "0213BA74", "021FD602=00000013"]
        env = dict(os.environ, BATTLEPOD_INI=self.ini_path())
        log = open(os.path.join(self.logs(), "join.log"), "w")
        self.joined = subprocess.Popen(argv, cwd=self.home[0], env=env, stdout=log, stderr=subprocess.STDOUT,
                                       stdin=subprocess.DEVNULL, creationflags=0x08000000 | 0x00000200)
        log.close()
        return "Joining the race on %s in seat %d: the cockpit opens, and the racer appears once that PC's race has started." % (host, seat)

    def career_entries(self):
        """A finished race (a time limit run out: the places frozen at the
        finish) as a career line for each person in it. Score is the game's
        own (its HUD's: 1000 to begin, less 500 a wreck, 500 a racer
        wrecked); place is the race's. A race stopped early has none."""
        b = self.battle()
        if not b or not b.get("finished") or not b.get("id") or not b.get("places"):
            return []
        pods = b.get("pods") or []
        gf = self.game_files()
        names = {v["id"]: v["name"] for v in self.vehicles(gf)} if self.is_game_files(gf) else {}
        track = re.sub(r"([a-z'])([A-Z])", r" ", b.get("scenario") or "")
        out = []
        for me in pods:
            if not me.get("human") or (me.get("remote") and not me.get("joined")):
                continue
            out.append({"match": b["id"], "time": b.get("started") or time.strftime("%Y-%m-%d %H:%M"),
                        "mission": track, "shown": track + " - Red Planet", "game": GAME,
                        "name": me["name"], "mech": names.get(me["vehicle"], "Racer %s" % me["vehicle"]),
                        "score": int(me.get("score") or 0), "kills": int(me.get("kills") or 0),
                        "deaths": int(me.get("deaths") or 0),
                        "place": me.get("place") or len(pods), "of": len(pods),
                        "players": [{"name": p["name"], "mech": names.get(p["vehicle"], ""),
                                     "score": int(p.get("score") or 0), "kills": int(p.get("kills") or 0),
                                     "deaths": int(p.get("deaths") or 0)} for p in pods]})
        return out

    def view(self):
        v = super().view()
        if v.get("available"):
            v["game"] = GAME
            v.pop("envs", None)
        return v
