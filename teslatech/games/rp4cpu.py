"""Red Planet 4's CPU racers.

The game has no computer drivers, so each CPU racer is a pod of its own: a copy of the game on
the console's PC, with no window, no sound and nothing drawn (about 190 MB and a few percent of a
core each), that this module drives. The other pods race it as they race each other.

A copy is a folder, <root>\\rp4\\cpu\\N: the game's files linked to, not copied, and its own
settings for our dinput8.dll (rp4/src/dinput8.c), which
    [net] address   makes it the pod at 127.0.0.(10+N) - how the egg names it to every pod, whose
                    own dinput8.dll knows its calls by the port they come from
    [bot] port      takes its throttle, stick and pedals from this module, by UDP
    [view], [sound] keep it out of sight
CPU racers come last in the egg: a later racer calls the earlier ones, so no pod calls a copy.

The driver reads its racer's place, turn and speed in the copy's memory 30 times a second, and
follows the track's racing line (rp4lines\\<track>.json, by teslatech/tools/rp4lines.py): it works
out the push that would bring it onto the line at the speed the next bend allows, and turns the
racer to push that way. Racers ride low, where they are fastest."""
import ctypes
import json
import logging
import math
import os
import random
import socket
import struct
import subprocess
import threading
import time

from ..common import conf

log = logging.getLogger("rp4")

MOST = 7                            # CPU racers in one race
LINES = os.path.join(os.path.dirname(os.path.abspath(__file__)), "rp4lines")
BOT_PORT = 1510
NAMES = ["Comet", "Nova", "Dusty", "Rusty", "Vector", "Sprocket", "Mirage", "Cinder", "Zephyr", "Gizmo"]
VEHICLES = ["speck", "bug", "chigger", "flea"]          # the racers it drives well
# pace: of the speed a bend allows; top: m/s; grip: how hard it corners, m/s2
SKILLS = {"1": dict(pace=.75, top=30, grip=8), "2": dict(pace=.88, top=42, grip=10),
          "3": dict(pace=1.0, top=60, grip=12), "4": dict(pace=1.0, top=95, grip=14)}
# In the game (rpl4opt.exe 4.11): the vtables of a racer and of its controls, and what is where in each
RACER, CONTROLS = 0x4DB21C, 0x4DAA84
CONTROLS_RACER, PLACE, TURN, SPEED = 0xC6, 0xF6, 0x102, 0x1BA
REVERSE = 0x3F                      # the button for reverse thrust
PRIORITY = 0x08000000                # CREATE_NO_WINDOW


def has_line(track):
    return os.path.isfile(os.path.join(LINES, track + ".json"))


def pick(count, seats):
    """The CPU racers' seats, unlike the pilots' in name and, while there are enough, in color."""
    from . import rp4
    taken = {s["pilot"].lower() for s in seats}
    names = [n for n in NAMES if n.lower() not in taken]
    used = [s["color"] for s in seats]
    colors = [c for c in rp4.COLOURS if c not in used] + [c for c in rp4.COLOURS if c in used]
    random.shuffle(names)
    return [{"pod": "CPU", "cpu": True, "address": "127.0.0.%d" % (11 + i), "pilot": names[i],
             "vehicle": random.choice(VEHICLES), "color": colors[i % len(colors)], "badge": "None"}
            for i in range(count)]


# ------------------------------------------------------------ the copies
def cpu_dir():
    return os.path.join(os.path.dirname(conf.find_dir("rp4", "game")), "cpu")


def make_copy(n, turn=0):
    """The folder of copy n, its files linked to the game's as they are now.
    turn: a count of the races, so that each calls the pods from ports of its own."""
    import _winapi
    game, d = conf.find_dir("rp4", "game"), os.path.join(cpu_dir(), str(n))
    os.makedirs(d, exist_ok=True)
    for f in os.scandir(game):
        to = os.path.join(d, f.name)
        if f.is_dir():
            if f.name.upper() in ("AUDIO", "GAUGE", "VIDEO") and not os.path.isdir(to):
                _winapi.CreateJunction(f.path, to)
        elif f.name.lower().endswith((".exe", ".dll", ".res")) or f.name.upper() == "RPDPL.INI":
            if os.path.exists(to):
                if os.path.samefile(f.path, to):
                    continue
                os.remove(to)
            os.link(f.path, to)
    with open(os.path.join(d, "environ.ini"), "w", encoding="latin-1", newline="") as f:
        f.write("L4CONTROLS=RIO\r\nDPLARG=1\r\nL4DPLCFG=RPDPL.INI\r\nTARGETFPS=60\r\n")
    with open(os.path.join(d, "rp4shim.ini"), "w", encoding="latin-1", newline="") as f:
        f.write("[rio]\r\nenabled=1\r\nport=1\r\n[net]\r\naddress=127.0.0.%d\r\nturn=%d\r\n[bot]\r\nport=%d\r\n"
                "[view]\r\nhide=1\r\ndraw=0\r\n[sound]\r\nmute=1\r\n[displays]\r\nvirtual=0\r\n" % (10 + n, turn, BOT_PORT))
    return d


class _Limits(ctypes.Structure):    # JOBOBJECT_EXTENDED_LIMIT_INFORMATION
    _fields_ = [("times", ctypes.c_int64 * 2), ("flags", ctypes.c_uint32), ("sizes", ctypes.c_size_t * 2),
                ("count", ctypes.c_uint32), ("affinity", ctypes.c_size_t), ("classes", ctypes.c_uint32 * 2),
                ("io", ctypes.c_uint64 * 6), ("memory", ctypes.c_size_t * 4)]


_job = None


def _tie(proc):
    """The copy ends with this program, however that ends."""
    global _job
    k = ctypes.WinDLL("kernel32", use_last_error=True)
    k.CreateJobObjectW.restype = ctypes.c_void_p
    if not _job:
        _job = k.CreateJobObjectW(None, None)
        lim = _Limits(flags=0x2000)                     # KILL_ON_JOB_CLOSE
        k.SetInformationJobObject(ctypes.c_void_p(_job), 9, ctypes.byref(lim), ctypes.sizeof(lim))
    if not k.AssignProcessToJobObject(ctypes.c_void_p(_job), ctypes.c_void_p(int(proc._handle))):
        log.warning("a CPU racer's game is not tied to the console (%d)", ctypes.get_last_error())


class _Region(ctypes.Structure):    # MEMORY_BASIC_INFORMATION
    _fields_ = [("base", ctypes.c_void_p), ("whole", ctypes.c_void_p), ("first", ctypes.c_uint32),
                ("part", ctypes.c_uint16), ("size", ctypes.c_size_t), ("state", ctypes.c_uint32),
                ("protect", ctypes.c_uint32), ("kind", ctypes.c_uint32)]


class Memory:
    """What is in a copy's memory: it is only ever read."""

    def __init__(self, proc):
        self.handle = ctypes.c_void_p(int(proc._handle))
        self.k = ctypes.WinDLL("kernel32")
        self.k.ReadProcessMemory.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t,
                                             ctypes.c_void_p]
        self.k.VirtualQueryEx.argtypes = [ctypes.c_void_p, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t]
        self.k.VirtualQueryEx.restype = ctypes.c_size_t

    def read(self, at, size):
        b = ctypes.create_string_buffer(size)
        return b.raw if self.k.ReadProcessMemory(self.handle, at, b, size, None) else None

    def find(self, *values):
        """{value: the places it is at} in the game's own data."""
        out, at, r = {v: [] for v in values}, 0x10000, _Region()
        while at < 0x7FFF0000 and self.k.VirtualQueryEx(self.handle, at, ctypes.byref(r), ctypes.sizeof(r)):
            base = r.base or 0
            data = self.read(base, r.size) if (r.state, r.kind, r.protect) == (0x1000, 0x20000, 4) else None
            for v in values if data else ():
                p = struct.pack("<I", v)
                i = data.find(p)
                while i >= 0:
                    out[v].append(base + i)
                    i = data.find(p, i + 1)
            at = base + r.size
        return out

    def own_racer(self):
        """The racer this copy's controls belong to."""
        found = self.find(RACER, CONTROLS)
        for c in found[CONTROLS]:
            b = self.read(c + CONTROLS_RACER, 4)
            if b and struct.unpack("<I", b)[0] in found[RACER]:
                return struct.unpack("<I", b)[0]
        return None


# ------------------------------------------------------------ the driving
def turned(v, q):
    """v, turned by the quaternion q (x, y, z, w)."""
    (a, b, c), (x, y, z, w) = v, q
    p, r, s = 2 * (y * c - z * b), 2 * (z * a - x * c), 2 * (x * b - y * a)
    return a + w * p + y * s - z * r, b + w * r + z * p - x * s, c + w * s + x * r - y * p


def speeds(leg, grip, top, pace, rise, doors=()):
    """The speed for each of a leg's points: what its bend allows, braked for in time."""
    out = [float(top)] * (len(leg) - 1) + [16.0]        # (it turns round in the zone)
    for i in range(4, len(leg) - 4):
        ax, az = leg[i][0] - leg[i - 4][0], leg[i][2] - leg[i - 4][2]
        bx, bz = leg[i + 4][0] - leg[i][0], leg[i + 4][2] - leg[i][2]
        bend = abs(math.atan2(ax * bz - az * bx, ax * bx + az * bz))
        out[i] = min(top, max(9.0, pace * math.sqrt(grip * 20 / max(bend, 1e-3))))
    for i in range(len(leg) - 2):
        slope = (leg[i + 2][1] - leg[i][1]) / 10
        if slope > .05:
            out[i] = min(out[i], max(9.0, rise / slope))
    for i, p in enumerate(leg):
        if any(math.hypot(p[0] - d[0], p[2] - d[2]) < 28 and abs(p[1] - d[1]) < 12 for d in doors):
            out[i] = 9.0                                # (a door: it opens in a few seconds as a racer comes)
    for i in range(len(out) - 2, -1, -1):
        out[i] = min(out[i], math.sqrt(out[i + 1] ** 2 + 2 * 7 * 5))
    return out


class Driver:
    LOOK, SETTLE, LEAN, GAIN = .7, .6, .6, 2.5          # s ahead; s to correct in; turn away from the way; steering
    CLIMB, RISE = 1000, 3.2                             # the stick before a slope; m/s it can climb (faster, it hits the slope)

    def __init__(self, legs, skill, lane=0.0, doors=()):
        self.doors = doors
        self.legs = [(g, speeds(g, skill["grip"], skill["top"], skill["pace"], self.RISE, doors)) for g in legs]
        self.leg = self.k = self.still = 0
        self.last = None
        self.back_until = 0
        self.lane = lane                                # m to the right of the line, where there is room
        self.place = None                               # (x, y, z, speed), for the others
        self.dist = 0.0
        self.freed = 0

    @staticmethod
    def _off(p, x, y, z):
        """How far a point of the line is: one on another deck, much further."""
        return math.hypot(p[0] - x, p[2] - z, 3 * max(0, abs(y - p[1]) - 6))

    def _nearest(self, leg, x, y, z, lo, hi):
        return min(range(lo, hi), key=lambda i: self._off(leg[i], x, y, z))

    def follow(self, x, y, z):
        """Where along the line it is; anywhere on it after a respawn."""
        jumped = self.last is None or math.dist(self.last, (x, z)) > 25
        if not jumped:
            self.dist += math.dist(self.last, (x, z))
        self.last = x, z
        leg = self.legs[self.leg][0]
        if jumped:
            best = None
            for n, (g, _) in enumerate(self.legs):
                k = self._nearest(g, x, y, z, 0, len(g))
                d = self._off(g[k], x, y, z) - (60 if n == self.leg else 0)
                if best is None or d < best[0]:
                    best = d, n, k
            self.leg, self.k = best[1:]
        else:
            self.k = self._nearest(leg, x, y, z, max(0, self.k - 6), min(len(leg), self.k + 40))
        if self.k >= len(self.legs[self.leg][0]) - 3:   # the zone: on to the next (the first leg is only from the start)
            self.leg = self.leg + 1 if self.leg + 1 < len(self.legs) else 1
            leg = self.legs[self.leg][0]
            self.k = self._nearest(leg, x, y, z, 0, min(60, len(leg)))

    def drive(self, now, place, q, speed, others=()):
        """(throttle, stick y, stick x, buttons) for where the racer is and how it moves."""
        x, y, z = place
        n = math.sqrt(sum(c * c for c in q)) or 1
        q = [c / n for c in q]
        fx, _, fz = turned((0, 0, -1), q)
        vx, _, vz = turned(speed, q)
        v = math.hypot(vx, vz)
        self.place = x, y, z, v
        self.follow(x, y, z)
        leg, limit = self.legs[self.leg]
        k = self.k
        i = min(len(leg) - 1, k + 2 + int(v * self.LOOK / 5))
        a, b = leg[max(0, i - 1)], leg[min(len(leg) - 1, i + 1)]
        w = math.hypot(b[0] - a[0], b[2] - a[2]) or 1
        rx, rz = -(b[2] - a[2]) / w, (b[0] - a[0]) / w          # to the right of the way
        want, lane = limit[min(len(limit) - 1, k + 1)], self.lane
        for ox, oy, oz, ov in others:                           # a slower racer close ahead: round it
            dx, dz = ox - x, oz - z
            ahead, side = dx * rz - dz * rx, dx * rx + dz * rz
            if 0 < ahead < 8 + v * .6 and abs(side) < 6 and abs(oy - y) < 6 and ov < v + 2:
                here = (x - leg[k][0]) * rx + (z - leg[k][2]) * rz
                lane = here + side + (7 if leg[i][4] - (here + side) > leg[i][3] + here + side else -7)
        lane = max(-leg[i][3], min(leg[i][4], lane))
        dx, dz = leg[i][0] + rx * lane - x, leg[i][2] + rz * lane - z
        d = math.hypot(dx, dz) or 1
        ux, uz = dx / d, dz / d
        ax, az = (ux * want - vx) / self.SETTLE + vx * .25, (uz * want - vz) / self.SETTLE + vz * .25   # the push needed
        side = ax * uz - az * ux
        along = max(ax * ux + az * uz, abs(side) * self.LEAN, 2.0)      # (never pointing back along the way)
        hx, hz = ux * along + uz * side, uz * along - ux * side
        e = (math.atan2(-hx, -hz) - math.atan2(-fx, -fz) + math.pi) % (2 * math.pi) - math.pi
        r = max(-1, min(1, self.GAIN * e))
        stick = 500 + (math.copysign(140 + 250 * abs(r), r) if abs(r) > .03 else 0)     # (dead to about 140)
        throttle, buttons = (1000 if v < want or abs(side) > 4 else 0), []
        if v > want + 3 and vx * fx + vz * fz > .8 * v:
            throttle, buttons = 1000, [REVERSE]
        if abs(e) > 1.0:
            throttle, buttons = (0 if v > 12 else 300), []
        floor = min(p[1] for p in leg[k:k + 4])
        rise = max(p[1] for p in leg[k:k + 4 + int(v * 1.5 / 5)])
        high = y - floor
        nose = 500 - (400 if high > 6 else 200 if high > 4 else 0)      # (down to the floor, where it is fast)
        if rise > floor + .6 and high < 7:
            nose = self.CLIMB
        if now < self.back_until:                       # against something: back off
            throttle, buttons, stick = 800, [REVERSE], 500
        else:
            self.still = self.still + 1 if v < 2 else max(0, self.still - 2)
            door = any(math.hypot(x - d[0], z - d[2]) < 20 for d in self.doors)
            if self.still > (200 if door else 45):      # (a shut door is waited for)
                self.back_until, self.still = now + 1.4, 0
                self.freed += 1
        return int(throttle), nose, int(stick), buttons


class Racers:
    """The CPU racers of one race: their games, and at the race's start their drivers."""

    turn = random.randrange(8)

    def __init__(self, seats, track, skill="2"):
        self.seats = seats
        with open(os.path.join(LINES, track + ".json"), encoding="ascii") as f:
            line = json.load(f)
        legs, doors = line["legs"], line["doors"]
        n = len(seats)
        self.drivers = [Driver(legs, SKILLS.get(str(skill), SKILLS["2"]), (i - (n - 1) / 2) * 2.0, doors)
                        for i in range(n)]
        self.procs = []
        self.done = threading.Event()

    def start(self):
        Racers.turn += 1
        for i in range(len(self.seats)):
            d = make_copy(i + 1, Racers.turn % 8)
            p = subprocess.Popen([os.path.join(d, "rpl4opt.exe"), "-net", "1501", "-windowed"], cwd=d,
                                 stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, creationflags=PRIORITY)
            _tie(p)
            self.procs.append(p)
        log.info("%d CPU racers' games started", len(self.procs))

    def go(self):
        """The race is on."""
        threading.Thread(target=self._drive, name="rp4-cpu", daemon=True).start()

    def _drive(self):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        memory, at, tries, ticks = [Memory(p) for p in self.procs], {}, {}, 0
        t0 = time.time()
        while not self.done.is_set():
            t = time.time()
            for i, m in enumerate(memory):
                if self.procs[i].poll() is not None:
                    self.drivers[i].place = None
                    continue
                try:
                    if i not in at:
                        if t >= tries.get(i, 0) and ticks % len(memory) == i:       # (one search a turn)
                            tries[i] = t + 1
                            own = m.own_racer()
                            if own:
                                at[i] = own
                        continue
                    b = m.read(at[i] + PLACE, SPEED + 12 - PLACE)
                    if not b:
                        del at[i]
                        continue
                    place, q = struct.unpack_from("<3f", b), struct.unpack_from("<4f", b, TURN - PLACE)
                    speed = struct.unpack_from("<3f", b, SPEED - PLACE)
                    if not all(map(math.isfinite, place + q + speed)):
                        continue
                    others = [d.place for d in self.drivers if d is not self.drivers[i] and d.place]
                    throttle, y, x, buttons = self.drivers[i].drive(t - t0, place, q, speed, others)
                    bits = sum(1 << n for n in buttons).to_bytes(16, "little")
                    sock.sendto(b"RP4C" + struct.pack("<5i", throttle, 0, 0, y, x) + bits,
                                (self.seats[i]["address"], BOT_PORT))
                except Exception:
                    log.exception("CPU racer %s", self.seats[i]["pilot"])
                    self.drivers[i].place = None
                    tries[i] = t + 5
                    at.pop(i, None)
            ticks += 1
            self.done.wait(max(0.0, .033 - (time.time() - t)))
        sock.close()

    def stop(self):
        self.done.set()
        for p in self.procs:
            if p.poll() is None:
                p.kill()
