"""Red Planet 4.11 - VWE's 2012 Tesla pod release (rpl4opt.exe) - on this PC.

The game lives in ..\\rp4\\game beside the launcher: the release's RP411
folder, the two runtime DLLs it needs (d3dx9_41, OpenAL) and battlepod's
rp4 shim (dinput8.dll), which answers the pod's RIO board - the only
controls its racer takes - from the keyboard and USB controllers.

A race is one racer on one track, from an egg file (the pods' own mission
format, -egg): this writes launcher.egg from the page's choices and runs
the game with it. The controls are the shim's rp4shim.ini; the race's
choices are rp4launch.ini, both beside the game.
"""
import configparser
import os
import socket
import subprocess
import threading
import time

import gpu
import rp4net

HERE = os.path.dirname(os.path.abspath(__file__))

# The release's maps (resource type 0x0E in RPL4.RES) and its racers (type 6).
# Names as the arcade's operators knew them, where known.
MAPS = [("wise", "Wise"), ("yip", "Yip"), ("pain", "Pain"), ("blade", "Blade"),
        ("lyzlane", "Lyz Lane"), ("otto", "Otto Bahn"), ("frstrm", "Firestorm"),
        ("burnt", "Burnt"), ("brewers", "Brewers Bane"), ("headoff", "Head Office"),
        ("headmf", "Head Office MF")]
VEHICLES = ["lepton", "proton", "quark", "bug", "speck", "chigger", "flea", "skeeter", "roach",
            "wasp", "mule", "broccoli", "vole", "burro", "grunt", "barge", "bttlbrg", "gator",
            "bull", "tarntula", "spitter", "roadblk", "ripper", "mantis", "puck", "dragon"]
COLOURS = ["Aqua", "Black", "Blue", "Green", "Pink", "Purple", "Red", "White"]
BADGES = ["None", "Celtic", "Desert", "Giraffe", "Hawaii", "Korean", "Lightning",
          "Razzle Dazzle", "Rising Sun", "Tiger Stripe"]

RACE = [("map", "wise"), ("vehicle", "speck"), ("pilot", "Pilot"), ("color", "Blue"),
        ("badge", "Celtic"), ("time", "day"), ("minutes", "0"), ("windowed", "1"),
        # the pod's other screens - the five MFDs, the radar, the plasma
        # sign - in windows of their own, as the Firestorm shim shows them
        ("screens", "1"),
        # a network race: the other pods' addresses, comma separated, and
        # whether this PC answers a console (rpl4opt -net 1501, restarted)
        ("pods", ""), ("pod", "0")]
# The shim's bindings the page shows ([joy] in rp4shim.ini), and what each is.
BINDINGS = [("throttle", "Throttle lever", "axis"), ("stick_x", "Steering (stick left and right)", "axis"),
            ("stick_y", "Stick forward and back", "axis"), ("pedal_left", "Left pedal", "axis"),
            ("pedal_right", "Right pedal", "axis"), ("b3F", "Reverse thrust (the throttle's button)", "button"),
            ("b40", "Stick trigger", "button"), ("b45", "Stick pinky button", "button"),
            ("b46", "Stick thumb button (low)", "button"), ("b47", "Stick thumb button (high)", "button"),
            ("b44", "Look left (hat)", "button"), ("b43", "Look right (hat)", "button"),
            ("b42", "Look up (hat)", "button"), ("b41", "Look behind (hat)", "button")]

# What the shim uses when rp4shim.ini names nothing (its A_DEF and BTN_DEF).
JOY_DEFAULTS = {"throttle": "Firestorm Throttle.X", "stick_x": "Firestorm Stick.X",
                "stick_y": "Firestorm Stick.Y", "b3F": "Firestorm Throttle.B1",
                "b40": "Firestorm Stick.B1", "b45": "Firestorm Stick.B2", "b46": "Firestorm Stick.B3",
                "b47": "Firestorm Stick.B4", "b44": "Firestorm Stick.HatLeft",
                "b43": "Firestorm Stick.HatRight", "b42": "Firestorm Stick.HatUp",
                "b41": "Firestorm Stick.HatDown"}


def find_home():
    g = os.path.normpath(os.path.join(HERE, "..", "rp4", "game"))
    return g if os.path.isfile(os.path.join(g, "rpl4opt.exe")) else None


def _ini(path):
    c = configparser.RawConfigParser(strict=False, interpolation=None)
    c.optionxform = str
    try:
        c.read(path, encoding="latin-1")
    except configparser.Error:
        pass
    return c


def _write(c, path):
    with open(path, "w", encoding="latin-1", newline="\r\n") as f:
        c.write(f)


def _tail(path, n=40):
    try:
        with open(path, "r", encoding="latin-1", errors="replace") as f:
            lines = [l.rstrip() for l in f if "MakeEntityRenderables" not in l]
        return lines[-n:]
    except OSError:
        return []


class RP4:
    def __init__(self):
        self.home = find_home()
        self.available = self.home is not None
        self.proc = None
        self.started = None
        self.lock = threading.Lock()
        self.pod_on = False             # this PC a pod: rpl4opt -net 1501, again as each race ends
        self.pod_proc = None
        self.race = None                # a network race this PC runs (rp4net.Race)
        self.net_log = []

    # ---- files
    def path(self, name):
        return os.path.join(self.home, name)

    def settings(self):
        c = _ini(self.path("rp4launch.ini"))
        s = {"race." + k: (c.get("race", k) if c.has_option("race", k) else d) for k, d in RACE}
        j = _ini(self.path("rp4shim.ini"))
        for k, _, _ in BINDINGS:
            s["joy." + k] = j.get("joy", k) if j.has_option("joy", k) else JOY_DEFAULTS.get(k, "")
        s["joy.deadzone"] = j.get("joy", "deadzone") if j.has_option("joy", "deadzone") else "4"
        for k in ("throttle", "stick_x", "stick_y", "pedal_left", "pedal_right"):
            s["invert." + k] = j.get("invert", k) if j.has_option("invert", k) else "0"
        return s

    def save(self, body):
        race = _ini(self.path("rp4launch.ini"))
        if not race.has_section("race"):
            race.add_section("race")
        shim = _ini(self.path("rp4shim.ini"))
        changed_shim = False
        known_race = dict(RACE)
        for k, v in (body or {}).items():
            v = ("%s" % v).strip() if v is not None else ""
            sec, _, key = k.partition(".")
            if sec == "race" and key in known_race:
                if key == "pilot":
                    v = "".join(ch for ch in v if " " <= ch <= "~")[:12]
                if key == "map" and v not in dict(MAPS):
                    continue
                if key == "vehicle" and v not in VEHICLES:
                    continue
                race.set("race", key, v)
            elif sec in ("joy", "invert") and (key in {b[0] for b in BINDINGS} or key == "deadzone"):
                if not shim.has_section(sec):
                    shim.add_section(sec)
                shim.set(sec, key, v)
                changed_shim = True
        _write(race, self.path("rp4launch.ini"))
        if changed_shim:
            _write(shim, self.path("rp4shim.ini"))

    # ---- the race
    def egg(self, s):
        """The release's TEST.EGG, with this race's choices."""
        try:
            with open(self.path("TEST.EGG"), "r", encoding="latin-1") as f:
                lines = f.read().splitlines()
        except OSError:
            raise ValueError("TEST.EGG is missing from %s" % self.home)
        out, section = [], ""
        for l in lines:
            t = l.strip()
            if t.startswith("["):
                section = t
            if section == "[mission]":
                if t.startswith("map="):
                    l = "map=" + s["race.map"]
                elif t.startswith("time="):
                    l = "time=" + ("night" if s["race.time"] == "night" else "day")
            elif section.startswith("[200."):
                if t.startswith("name="):
                    l = "name=" + (s["race.pilot"] or "Pilot")
                elif t.startswith("vehicle="):
                    l = "vehicle=" + s["race.vehicle"]
                elif t.startswith("color=") or t.startswith("//color="):
                    c = t.split("=", 1)[1]
                    l = ("color=" if c == s["race.color"] else "//color=") + c
                elif t.startswith("badge=") or t.startswith("//badge="):
                    c = t.split("=", 1)[1]
                    l = ("badge=" if c == s["race.badge"] else "//badge=") + c
            out.append(l)
        return "\r\n".join(out) + "\r\n"

    def prefer_fast_gpu(self):
        """A laptop's discrete card for the game (Windows' per-app graphics
        preference, as the launcher sets for MW4): it drew on the AMD part."""
        try:
            if gpu.discrete():
                gpu.prefer_fast([self.path("rpl4opt.exe")])
        except Exception:
            pass

    def running(self):
        return self.proc is not None and self.proc.poll() is None

    def start(self, body=None):
        if not self.available:
            raise ValueError("Red Planet 4 is not here: no rp4\\game folder beside the launcher")
        for f in ("dinput8.dll", "d3dx9_41.dll", "OpenAL32.dll"):
            if not os.path.isfile(self.path(f)):
                raise ValueError("%s is missing from %s" % (f, self.home))
        if body:
            self.save(body)
        self.stop()
        s = self.settings()
        with open(self.path("launcher.egg"), "w", encoding="latin-1", newline="") as f:
            f.write(self.egg(s))
        self.write_environ(s)
        self.prefer_fast_gpu()
        argv = [self.path("rpl4opt.exe"), "-egg", "launcher.egg"] + self.window_args(s)
        self.proc = subprocess.Popen(argv, cwd=self.home)
        self.started = time.time()
        # A time limit is the launcher's: an egg race runs until it is
        # stopped (the pods' console ended theirs), and its length= is not
        # read. The track appears about 30 s after the start.
        minutes = float(s["race.minutes"] or 0)
        if minutes > 0:
            proc = self.proc

            def limit():
                time.sleep(minutes * 60 + 30)
                if self.proc is proc and self.running():
                    self.stop()
            threading.Thread(target=limit, daemon=True).start()
        name = dict(MAPS).get(s["race.map"], s["race.map"])
        return "Racing the %s on %s: the game's window opens in a few seconds, the track about twenty seconds later." % (
            s["race.vehicle"], name)

    def stop(self):
        if self.running():
            try:
                self.proc.terminate()
                self.proc.wait(10)
            except Exception:
                pass
        self.proc = None
        # a game started some other way (Play RP4.cmd) too
        subprocess.run(["taskkill", "/F", "/IM", "rpl4opt.exe"], capture_output=True,
                       creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0))

    # ---- network races
    def net_say(self, line):
        self.net_log = (self.net_log + [time.strftime("%H:%M:%S ") + line])[-60:]

    def write_environ(self, s):
        """The game's environment, and the shim's screens. The racer takes
        only the pod's board, which the shim answers. With the pod's screens
        the game is started full screen - it gives the gauges monitors only
        then - and the shim makes every screen a window: two monitors that
        are not there (the radar's 640x480, the MFD card's 1280x480) whose
        frames it draws in the MFD and radar windows, and the plasma sign
        on COM2. L4GAUGE turns the gauges on (the game draws none without it)."""
        screens = s.get("race.screens", "1") != "0"
        with open(self.path("environ.ini"), "w", encoding="latin-1", newline="") as f:
            f.write("L4CONTROLS=RIO\r\nDPLARG=1\r\nL4DPLCFG=RPDPL.INI\r\nTARGETFPS=%s\r\n%s"
                    % (s.get("race.fps") or "120", "L4GAUGE=640x480x16\r\nL4PLASMA=COM2\r\n" if screens else ""))
        shim = _ini(self.path("rp4shim.ini"))
        if not shim.has_section("displays"):
            shim.add_section("displays")
        want = "2" if screens else "0"
        if not shim.has_option("displays", "virtual") or shim.get("displays", "virtual") != want:
            shim.set("displays", "virtual", want)
            _write(shim, self.path("rp4shim.ini"))

    def window_args(self, s):
        if s.get("race.screens", "1") != "0":
            return []
        return ["-windowed"] if s["race.windowed"] != "0" else []

    def pod_start(self):
        """This PC as a pod: the game waits on port 1501 for a console's egg,
        races, and exits; it is started again, as the pods' RPLoop.bat did."""
        if self.pod_on:
            return
        self.pod_on = True

        def loop():
            while self.pod_on:
                s = self.settings()
                self.write_environ(s)
                self.prefer_fast_gpu()
                argv = [self.path("rpl4opt.exe"), "-net", "1501"] + self.window_args(s)
                self.pod_proc = subprocess.Popen(argv, cwd=self.home)
                self.net_say("pod: waiting for a console's race")
                self.pod_proc.wait()
                time.sleep(2)
        threading.Thread(target=loop, daemon=True).start()

    def pod_stop(self):
        self.pod_on = False
        if self.pod_proc and self.pod_proc.poll() is None:
            self.pod_proc.terminate()

    def net_egg(self, s, addresses):
        """The race's egg as the Tesla Console wrote one (RPMission.ToEggString):
        a [ADDRESS] section for each pod's racer."""
        minutes = float(s["race.minutes"] or 0) or 5
        lines = ["[mission]", "adventure=Red Planet", "map=" + s["race.map"], "scenario=race",
                 "time=" + ("night" if s["race.time"] == "night" else "day"), "weather=soup",
                 "temperature=0", "compression=0", "length=%d" % int(minutes * 60), "[pilots]"]
        lines += ["pilot=" + a for a in addresses]
        for i, a in enumerate(addresses):
            own = i == 0
            lines += ["[%s]" % a, "hostType=0", "dropzone=one",
                      "name=" + ((s["race.pilot"] or "Pilot") if own else "Pod %d" % (i + 1)),
                      "bitmapindex=%d" % (i + 1), "loadzones=1",
                      "vehicle=" + (s["race.vehicle"] if own else VEHICLES[(VEHICLES.index(s["race.vehicle"]) + i) % len(VEHICLES)]),
                      "color=" + (s["race.color"] if own else COLOURS[(COLOURS.index(s["race.color"]) + i) % len(COLOURS)]),
                      "badge=" + s["race.badge"]]
        # the release's own ordinal bitmaps (TEST.EGG's [ordinals] on)
        try:
            with open(self.path("TEST.EGG"), "r", encoding="latin-1") as f:
                t = f.read().splitlines()
            lines += t[next(i for i, l in enumerate(t) if l.strip() == "[ordinals]"):]
        except (OSError, StopIteration):
            pass
        return "\r\n".join(lines) + "\r\n"

    def start_net(self, body=None):
        """A race over the network: this PC's pod and the others in race.pods."""
        if body:
            self.save(body)
        s = self.settings()
        others = [a.strip() for a in s["race.pods"].replace(";", ",").split(",") if a.strip()]
        self.stop()
        if self.race:
            self.race.stop()
        self.pod_start()
        me = socket.gethostbyname(socket.gethostname())
        addresses = [me] + others
        egg = self.net_egg(s, addresses)
        self.race = rp4net.Race(["127.0.0.1"] + others, egg, log=self.net_say)
        minutes = float(s["race.minutes"] or 0) or 5
        race = self.race
        threading.Thread(target=lambda: race.run(length=minutes * 60 + 5), daemon=True).start()
        return "A network race on %s: %d pod%s. Each pod's game takes the egg, loads and starts together." % (
            dict(MAPS).get(s["race.map"], s["race.map"]), len(addresses), "" if len(addresses) == 1 else "s")

    def stop_net(self):
        if self.race:
            self.race.stop()
            self.race = None

    def view(self):
        if not self.available:
            return {"available": False}
        return {"available": True, "home": self.home, "running": self.running(),
                "settings": self.settings(), "maps": [{"id": m, "name": n} for m, n in MAPS],
                "vehicles": VEHICLES, "colours": COLOURS, "badges": BADGES,
                "bindings": [{"key": k, "label": l, "kind": t} for k, l, t in BINDINGS],
                "shim": os.path.isfile(self.path("dinput8.dll")),
                "log": _tail(self.path("rpl4.log")), "shim_log": _tail(self.path("rp4shim.log"), 20),
                "pod": self.pod_on, "net_log": self.net_log[-25:],
                "net_running": bool(self.race and not self.race.stop_flag)}
