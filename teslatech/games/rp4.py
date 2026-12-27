"""Red Planet 4.0 (VWE's 2012 Tesla release, rpl4opt.exe) in TeslaTech.

The console sets the race up and runs it as the Tesla Console did: each
seated pod runs `rpl4opt -net 1501` (started by the pod at launch), the
console sends them the egg - the race, its racers - launches them
together, follows the scores, and stops them at the race's length or when
the operator ends it (munga.py).

Catalogue: the Tesla Console's own (RPConfig.xml): maps, racers, colours,
badges, time, weather; the Martian Death Race does not run on Freezemoon's
Freeway (headmf). Pictures of the maps and racers, where the release has
them, are in <root>\\rp4\\art (not in git: the release's).
"""
import logging
import os
import subprocess
import threading
import time

from ..common import conf
from . import munga, rp4cpu

log = logging.getLogger("rp4")

GAME_ID = "rp4"
MAPS = [("wise", "Wiseguy's Wake"), ("lyzlane", "Lyz's Lane"), ("yip", "Yip's Yahoorama"),
        ("blade", "Blade's Edge"), ("otto", "Berserker's Bahnzai"), ("frstrm", "Firestorm's Fury"),
        ("burnt", "Burnt Cookies"), ("brewers", "Brewer's Bane"), ("pain", "Paingod's Passage"),
        ("headoff", "Freezemoon's Freeway")]
# key, name, its picture (the release shares one between a class of racers).
# The Tesla Console also lists the Black Speck (blkspk), but this release
# has no such racer: an egg with it crashes the game as it loads.
VEHICLES = [("quark", "Quark", "Quark"), ("lepton", "Lepton", "Quark"), ("proton", "Proton", "Quark"),
            ("bug", "Bug", "Bug"), ("speck", "Speck", "Bug"),
            ("chigger", "Chigger", "Skeeter"), ("flea", "Flea", "Skeeter"), ("roach", "Roach", "Skeeter"),
            ("skeeter", "Skeeter", "Skeeter"), ("wasp", "Wasp", "Skeeter"), ("barge", "Barge", "Mule"),
            ("broccoli", "Screaming Broccoli", "Mule"), ("burro", "Burro", "Mule"), ("mule", "Mule", "Mule"),
            ("bttlbrg", "Battle Barge", "Vole"), ("gator", "Gator", "Vole"), ("grunt", "Grunt", "Vole"),
            ("vole", "Vole", "Vole"), ("bull", "Bull", "Bull"), ("tarntula", "Tarantula", "Bull"),
            ("mantis", "Mantis", "Roadblock"), ("ripper", "Ripper", "Roadblock"),
            ("roadblk", "Road Block", "Roadblock"), ("spitter", "Spitter", "Roadblock"),
            ("puck", "Armadillo", "Armadillo"), ("dragon", "Dragon", "Police")]
COLOURS = ["Red", "Blue", "Green", "White", "Pink", "Aqua", "Yellow", "Purple", "Black"]
BADGES = [("None", "None"), ("Celtic", "Celtic"), ("Desert", "Desert"), ("Flames", "Flames"),
          ("Giraffe", "Giraffe"), ("Hawaii", "Hawaii"), ("Korean", "Korean Camo"), ("Lightning", "Lightning"),
          ("Razzle Dazzle", "Razzle Dazzle"), ("Rising Sun", "Rising Sun"), ("Tiger Stripe", "Tiger Stripes")]
LENGTHS = [3, 5, 7, 10, 15, 20]
MOST = 8                # racers in a race


def schema():
    """What the console's match setup shows: the race's settings, and each
    seat's. `choice` options are (value, label[, picture])."""
    return {
        "settings": [
            {"key": "map", "label": "Track", "type": "choice", "default": "wise",
             "options": [(k, n, "/art/rp4/maps/%s.png" % k) for k, n in MAPS]},
            {"key": "time", "label": "Time of day", "type": "choice", "default": "day",
             "options": [("day", "Day"), ("night", "Night")]},
            {"key": "weather", "label": "Weather", "type": "choice", "default": "clear",
             "options": [("clear", "Clear"), ("fog", "Light fog"), ("soup", "Heavy fog")]},
            {"key": "minutes", "label": "Length", "type": "choice", "default": "5",
             "options": [(str(m), "%d minutes" % m) for m in LENGTHS]},
            {"key": "compression", "label": "Score compression", "type": "toggle", "default": "0",
             "help": "Keeps the racers' scores closer together"},
            {"key": "bots", "label": "CPU racers", "type": "choice", "default": "0",
             "options": [(str(n), "None" if not n else "%d" % n) for n in range(rp4cpu.MOST + 1)]},
            {"key": "skill", "label": "CPU skill", "type": "choice", "default": "2",
             "options": [("1", "Rookie"), ("2", "Regular"), ("3", "Veteran"), ("4", "Extreme")]},
        ],
        "seat": [
            {"key": "vehicle", "label": "Racer", "type": "choice", "default": "speck",
             "options": [(k, n, "/art/rp4/vehicles/%s.png" % p) for k, n, p in VEHICLES]},
            {"key": "color", "label": "Color", "type": "choice", "default": "Blue",
             "options": [(c, c) for c in COLOURS]},
            {"key": "badge", "label": "Badge", "type": "choice", "default": "Celtic", "options": BADGES},
        ],
        # different colours for each seat, so the racers can be told apart
        "seat_defaults": [{"color": c} for c in ("Blue", "Red", "Green", "Yellow")],
        "scoreboard": {"score": "Score", "scored": "Zones", "kills": "Kills"},
        "name_len": 20,
    }


def check(settings, seats):
    """Before a setup is taken: what it asks for that cannot be raced."""
    bots = int(settings.get("bots") or 0)
    if bots and not rp4cpu.has_line(settings["map"]):
        raise ValueError("CPU racers do not know %s yet: choose %s" % (
            dict(MAPS)[settings["map"]], ", ".join(n for k, n in MAPS if rp4cpu.has_line(k))))
    if bots + len(seats) > MOST:
        raise ValueError("Red Planet 4.0 takes %d racers at most, CPU racers included" % MOST)


def vehicle_name(key):
    return next((n for k, n, _ in VEHICLES if k == key), key)


def describe_seat(seat):
    """What a pod's splash shows of its racer."""
    badge = dict(BADGES).get(seat.get("badge"), seat.get("badge"))
    return {"vehicle": vehicle_name(seat.get("vehicle")), "colour": seat.get("color"),
            "badge": badge if badge and badge != "None" else ""}


# ------------------------------------------------------------ the egg
def name_bitmap(name, w, h):
    """A pilot's name for the plasma sign, as the Tesla Console drew it
    (PlasmaBitmaps): Microsoft Sans Serif from 24 points down until it fits,
    centred, no smoothing; rows of hex, the high bit leftmost."""
    from PIL import Image, ImageDraw, ImageFont
    path = os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "Fonts", "micross.ttf")
    pt = 24
    while True:
        px = max(1, round(pt * 96 / 72))
        try:
            f = ImageFont.truetype(path, px)
        except OSError:
            f = ImageFont.load_default()
        box = f.getbbox(name or " ")
        if (box[2] - box[0] <= w and box[3] - box[1] <= h) or pt <= 1:
            break
        pt = pt // 2 if pt <= 2 else pt - 2
    im = Image.new("1", (w, h), 0)
    d = ImageDraw.Draw(im)
    d.fontmode = "1"
    d.text((w / 2, h / 2), name, font=f, fill=1, anchor="mm")
    raw = im.tobytes()
    rows = ["bitmap=" + raw[y * (w // 8):(y + 1) * (w // 8)].hex().upper() for y in range(h)]
    return rows + ["x=%d" % w, "y=%d" % h]


def ordinals():
    """The release's own place bitmaps (TEST.EGG's [ordinals] on)."""
    try:
        with open(os.path.join(game_dir(), "TEST.EGG"), encoding="latin-1") as f:
            t = f.read().splitlines()
        return t[next(i for i, l in enumerate(t) if l.strip() == "[ordinals]"):]
    except (OSError, StopIteration):
        return []


def egg(settings, seats):
    """The race's egg as the Tesla Console wrote it (RPMission.ToEggString):
    seats = [{"address", "pilot", "vehicle", "color", "badge"}], in the
    order their hosts are numbered (2, 3, ...)."""
    minutes = float(settings.get("minutes") or 5)
    lines = ["[mission]", "adventure=Red Planet", "map=" + settings.get("map", "wise"), "scenario=race",
             "time=" + settings.get("time", "day"), "weather=" + settings.get("weather", "clear"),
             "temperature=0", "compression=" + ("1" if str(settings.get("compression")) == "1" else "0"),
             "length=%d" % int(minutes * 60), "[pilots]"]
    lines += ["pilot=" + s["address"] for s in seats]
    for i, s in enumerate(seats, 1):
        lines += ["[%s]" % s["address"], "hostType=0", "dropzone=one", "name=" + s["pilot"],
                  "bitmapindex=%d" % i, "loadzones=1", "vehicle=" + s["vehicle"], "color=" + s["color"],
                  "badge=" + s["badge"]]
    names = [s["pilot"] for s in seats]
    lines += ["[largebitmap]"] + ["bitmap=BitMap::Large::%s" % n for n in names]
    lines += ["[smallbitmap]"] + ["bitmap=BitMap::Small::%s" % n for n in names]
    for n in names:
        lines += ["[BitMap::Large::%s]" % n] + name_bitmap(n, 128, 32) + ["width=8"]
        lines += ["[BitMap::Small::%s]" % n] + name_bitmap(n, 64, 16) + ["width=4"]
    lines += ordinals()
    return "\r\n".join(lines) + "\r\n"


# ------------------------------------------------------------ the race, from the console
class Match:
    """One race. seats: [{"pod", "address", "pilot", "vehicle", ...}].
    on_change() is called whenever there is something new to show."""

    def __init__(self, settings, seats, on_change=None):
        self.settings = settings
        cpu = rp4cpu.pick(int(settings.get("bots") or 0), seats)
        self.cpu = rp4cpu.Racers(cpu, settings["map"], settings.get("skill")) if cpu else None
        self.seats = seats = seats + cpu            # (theirs last: see rp4cpu)
        self.length = int(float(settings.get("minutes") or 5) * 60)
        self.on_change = on_change or (lambda: None)
        self.phase = "starting"
        self.started = None
        self.ended = None
        self.error = None
        self.log_lines = []
        self.lock = threading.Lock()
        # the racers by host: 2 for the first seat, 3 for the next...
        self.board = {i + 2: {"pod": s["pod"], "pilot": s["pilot"], "vehicle": vehicle_name(s["vehicle"]),
                              "score": 0, "scored": 0, "kills": 0, "deaths": 0, "boosts": 0, "final": None,
                              "cpu": bool(s.get("cpu"))}
                      for i, s in enumerate(seats)}
        self.race = munga.Race([s["address"] for s in seats], egg(settings, seats), self.length,
                               on_event=self._event, on_phase=self._phase, log=self._log,
                               spare=[s["address"] for s in cpu])

    def _log(self, msg):
        log.info(msg)
        with self.lock:
            self.log_lines = (self.log_lines + [time.strftime("%H:%M:%S ") + msg])[-60:]
        self.on_change()

    def _phase(self, name):
        self.phase = name
        if name == "running":
            self.started = time.time()
            if self.cpu:
                self.cpu.go()
        if name == "ended":
            self.ended = time.time()
        self.on_change()

    def _event(self, pod, name, ints):
        with self.lock:
            r = self.board.get(ints[0]) if ints else None
            if not r:
                return
            if name == "score" and len(ints) >= 2:
                r["score"] = ints[1]
            elif name == "final" and len(ints) >= 2:
                r["final"] = r["score"] = ints[1]
            elif name == "scored":
                r["scored"] += 1
            elif name == "killed" and len(ints) >= 2:
                r["deaths"] += 1
                k = self.board.get(ints[1])
                if k and ints[1] != ints[0]:
                    k["kills"] += 1
            elif name == "booster" and len(ints) >= 2 and ints[1]:
                r["boosts"] += 1
        self.on_change()

    def pod_run(self, seat):
        """What a pod is told at launch: nothing - its game waits for the
        console to connect to it."""
        return {}

    def start(self):
        def go():
            try:
                if self.cpu:
                    self.cpu.start()
                ok = self.race.run()
                if not ok:
                    self.error = self.race.error
            except Exception as e:
                log.exception("the race")
                self.error = str(e)
            finally:
                if self.cpu:
                    self.cpu.stop()
            self.phase = "ended"
            self.ended = self.ended or time.time()
            self.on_change()
        threading.Thread(target=go, name="rp4-race", daemon=True).start()

    def end(self):
        self._log("ended by the operator")
        self.race.stop()

    def standings(self):
        """The racers, best first, with their places."""
        with self.lock:
            rows = [dict(r, host=h) for h, r in self.board.items()]
        rows.sort(key=lambda r: -r["score"])
        for i, r in enumerate(rows):
            r["place"] = i + 1
        return rows

    def remaining(self):
        if self.phase != "running" or not self.started:
            return None
        return max(0, int(self.length - (time.time() - self.started)))

    def state(self):
        return {"phase": self.phase, "length": self.length, "remaining": self.remaining(),
                "standings": self.standings(), "error": self.error, "log": self.log_lines[-12:]}


# ------------------------------------------------------------ the game, on a pod
def game_dir():
    return conf.find_dir("rp4", "game")


def pod_start(pod_settings, windowed, run=None):
    """Start this pod's Red Planet 4 for a race: the game waits on port 1501
    for the console's egg. Its environment and the rp4 shim's settings are
    written first: the board (the shim's, or the pod's own RIO board if
    [controls] rio names its port), the gauges on the pod's MFD and radar
    monitors (or, with fewer than three monitors, in the shim's windows),
    the plasma sign through the shim."""
    from ..common import sysinfo
    d = game_dir()
    exe = os.path.join(d, "rpl4opt.exe")
    if not os.path.isfile(exe):
        raise ValueError("Red Planet 4 is not on this pod (%s)" % exe)
    rio = pod_settings.get("controls", "rio")
    controls = "RIO:" + rio if rio else "RIO"
    with open(os.path.join(d, "environ.ini"), "w", encoding="latin-1", newline="") as f:
        f.write("L4CONTROLS=%s\r\nDPLARG=1\r\nL4DPLCFG=RPDPL.INI\r\nTARGETFPS=120\r\n"
                "L4GAUGE=640x480x16\r\nL4PLASMA=COM2\r\n" % controls)
    shim = os.path.join(d, "rp4shim.ini")
    real_gauges = len(sysinfo.monitors()) >= 3 and not windowed
    conf.set_ini(shim, "displays", "virtual", "0" if real_gauges else "2")
    conf.set_ini(shim, "rio", "enabled", "0" if rio else "1")
    log.info("starting Red Planet 4 for a race (%s, gauges %s)", controls,
             "on the pod's monitors" if real_gauges else "in windows")
    return subprocess.Popen([exe, "-net", str(munga.PORT)], cwd=d)
