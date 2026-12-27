#!/usr/bin/env python3
"""The centre: a network of emulated pods, CPU pilots, and the operator's view.

Every pod is a whole emulated cockpit - `battlepod.exe` with no window for a
bot, `cockpit.exe --live-pod` for a person - joined to this hub by `--net`.
The hub is what the ARCNET segment and the operator console were:

  * it starts the game on each pod the way the console's own log does it -
    a welcome with the visibility range, a MECH_CLASS for every pod's
    vehicle, the scenario's map as 0xE4s, then PLAYER_LINK to the pod's own;
  * it relays every packet a pod transmits to all the others, which is the
    whole of multiplayer (DEVICES.md, *Two pods*);
  * it reads the 0xEC position broadcasts going past and so knows where every
    Mech is, which is what the operator's view and the CPU pilots are made of.

A CPU pilot drives its pod through the panel's own input reports - analog C0
for throttle and stick, B1/B0 for buttons - exactly as a person would. It
steers toward the nearest other Mech, closes at full throttle, and fires when
it is pointing at it. What happens then - hits, damage, death - is the pod's
firmware, not the hub.

usage:
  hub.py [--scenario NAME] [--bots N] [--human] [--vehicles 0,8,12,...]
         [--port P] [--seconds S] [--names Ace,...] [--paint 0,11,...] [--state FILE]
         [--bin DIR] [--logs DIR] [--remote N --listen 0.0.0.0]

Needs VWE_GAME_FILES, `make` (and `make cockpit` for --human). Pod output
goes to build/pod<N>.log (--logs). The programs are build/'s, or --bin's
(a packaged copy keeps them elsewhere). With --human the centre closes when
the person's cockpit does. --state keeps a JSON file of the battle as it
goes - where every Mech is, who is down, who destroyed whom - for a launcher
to draw the operator's view and the scores from; it says "over" at the end.

--remote N keeps seats for N people on other PCs: pods 2 .. N+1 (after this
PC's own, before the CPU pilots), not started here - each is a cockpit on
its own PC run with --net THIS-PC:PORT --net-node SEAT and POD_ARGS, which
the launcher's "Join a battle" does - and it needs --listen 0.0.0.0 to be
reached. Their names and Mechs are the operator's to give, as the arcade's
console did.
--paint gives each Mech its paint, the person first: MECH_CLASS +0x4E, which
the pod files as the Mech's var 1 and its models read as a scheme (tens: 0
desert, 1 green, 2 black, 3 white, 4 grey, 5 red) and an accent (units: 0 red,
1 green, 2 blue, 3 yellow, 4 white, 5 black, 6 grey, 7 purple). Left out, every
Mech is desert with an accent of its own, in that order.

The wire between the hub and its pods is docs/api.md.
"""
import json
import math
import random
import os
import socket
import struct
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
sys.path.insert(0, HERE)
import mapsend  # noqa: E402
import console_view  # noqa: E402

# Opcodes only the console and the router send. The console's own packets
# come back from pods only as forwards, which the origin check drops; a pod
# does send 0xE4 and 0xED of its own - a thing it made, the escape pod it
# climbs into when its Mech dies - and those are relayed.
CONSOLE_OPS = {0xE5, 0xEE, 0xC4, 0xC6} | set(range(0xF6, 0x100))

POD_ARGS = ["--duart", "11000", "--rstub", "3FF00000", "--rirq", "--astub",
            "--monitor", "--clock", "2000808", "--set", "40000100=1234567",
            "--steps", "1000000000000", "--top", "0"]


def pkt(op, n, fields):
    b = bytearray(n)
    b[0] = op
    for off, fmt, v in fields:
        struct.pack_into(fmt, b, off, v)
    return bytes(b)


def addressed(p, node):
    """Set a console packet's +0x08/+0x09: net 1 and a node - the pod the
    message is for, or the pod a thing belongs to (0 for the game's)."""
    b = bytearray(p)
    b[8], b[9] = 1, node
    return bytes(b)


def rio(data):
    """One Remote I/O report, framed as the panel board frames it."""
    d = bytes(data)
    return bytes([1, 0, len(d), len(d)]) + d + bytes([sum(d) & 0xFF])


class Mech:
    def __init__(self, thing):
        self.thing = thing
        self.x = self.y = self.z = 0.0
        self.heading = 0.0
        self.speed = 0.0
        self.seen = 0.0


# Red Planet's vehicles (Vehicle_List order) and their weapon slots, from
# the ROM's loadouts (0x0217ACB0): (slot, how it fires).
RP_WEAPONS = {7: [(6, "rivet")], 8: [(6, "charge")], 9: [(6, "drill")], 10: [(6, "rivet"), (7, "rivet")],
              11: [(6, "drill")], 12: [(6, "rivet")], 13: [(6, "drill")], 14: [(6, "rivet")],
              15: [(6, "charge")], 16: [(6, "rivet"), (7, "rivet")], 17: [(6, "drill"), (7, "drill")],
              18: [(6, "drill"), (7, "drill")]}


# Red Planet's CPU racers by skill (--rp-skill): how much of what the track
# has taught them (rplearn.py) each may use. frac: the share of a stretch's
# proven safe speed it may go to, where that is above what the route map
# allows; base: its own speed limits, scaled; boost: clean boost passes a
# straight needs before it boosts there (0: never); weapons: 0 never, 1 at
# whoever is lined up, 2 people first. A rookie is careless rather than
# slow: cautious, at 80% of the limits, it scored above the regulars (657
# against 543 over 16 tracks) - the game takes more for a bump than speed
# earns - so it goes at 90% and does not brake for the wall ahead.
# What sets the levels apart against people, as all four score much alike
# against each other - and a score falls only by bumps and wrecks, so a
# rookie must be sloppy, not slow: noise, a wandering steering error
# (degrees); bendbrake/wallbrake off, into bends and at walls too fast;
# share, a cap - ahead of that share of the best person's score it eases off
# (it cannot fall back by slowing alone); hunt, an armed racer steering for a
# person near and ahead; spray, how loose a line it fires on.
# On a line of its own (rpdrive.py): pace, the share of top speed it uses;
# corner, of its grip; noise, metres it wanders off the line.
RP_SKILLS = {1: {"pace": 0.27, "corner": 0.3, "wander": 5.0, "name": "rookie", "frac": 0.0, "base": 0.9, "boost": 0, "weapons": 0, "hazards": False,
                 "wallbrake": False, "bendbrake": False, "noise": 12.0, "share": 0.75},
             2: {"pace": 0.42, "corner": 0.5, "wander": 2.0, "name": "regular", "frac": 0.85, "base": 1.0, "boost": 0, "weapons": 1, "hazards": True,
                 "noise": 3.0, "share": 0.95},
             3: {"pace": 0.75, "corner": 0.8, "wander": 0.5, "name": "veteran", "frac": 0.95, "base": 1.0, "boost": 3, "weapons": 2, "hazards": True,
                 "noise": 1.0},
             4: {"pace": 1.0, "corner": 1.0, "wander": 0.0, "name": "extreme", "frac": 1.0, "base": 1.0, "boost": 1, "weapons": 2, "hazards": True,
                 "hunt": True, "spray": 2.0}}


def btlearn_cell(x, y):
    return int(math.floor(x / 20.0)), int(math.floor(y / 20.0))


def rplearn_cell(x, y):
    return int(math.floor(x / 10.0)), int(math.floor(y / 10.0))


class Pod:
    def __init__(self, node, vehicle, human, name="", remote=False):
        self.node = node
        self.vehicle = vehicle
        self.human = human
        self.remote = remote    # a person on another PC: not started here
        self.name = name or ("Pod %d" % node)
        self.addr = None
        self.outbox = []
        self.started = 0.0
        self.proc = None
        self.log = None
        self.firing = False
        self.fire_at = 0.0
        self.down = False
        self.respawn_at = 0.0   # when a destroyed Mech drops in again (--respawn)
        self.mech_pkt = None    # its MECH_CLASS, as the game began
        self.paint = 0          # MECH_CLASS +0x4E: scheme x 10 + accent (--paint)
        self.moded = 0
        self.ops = {}
        self.pool = []


class Hub:
    def __init__(self, args):
        self.args = args
        self.damage = float(getattr(args, "damage", 1.0) or 1.0)
        self.hit_times = {}     # thing -> times it was hit
        self.aimstats = {}      # press kind -> [presses, hits]
        self.dealt = {}         # node -> hits its pod sent (0xBA)
        self.dealt_ea = {}      # node -> hits the owners credit it with (0xEA, every weapon)
        self.wshots = {}        # node -> a CPU racer's weapon uses
        self.boosts = {}        # node -> its boosts (HUB_RP_BOOST)
        self.chutes_used = {}   # node -> its chutes
        self.gf = os.environ.get("VWE_GAME_FILES")
        if not self.gf:
            sys.exit("hub: set VWE_GAME_FILES")
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_RCVBUF, 1 << 22)
        self.sock.bind((args.listen, args.port))
        self.sock.setblocking(False)
        self.mechs = {}
        self.pods = []
        self.relayed = 0
        self.forwards = 0
        self.unicast = 0
        self.kills = []
        self.hits = {}
        self.last_hit = {}      # thing -> (who hit it last, when)
        n = 0
        names = [s.strip() for s in (args.names or "").split(",")]
        if args.human:
            n += 1
            self.pods.append(Pod(n, args.vehicles[0], True, names[0] if names else ""))
        for i in range(args.remote):
            n += 1
            self.pods.append(Pod(n, args.vehicles[n - 1], True, names[n - 1] if n - 1 < len(names) else "",
                                 remote=True))
        for i in range(args.bots):
            n += 1
            self.pods.append(Pod(n, args.vehicles[n - 1], False, names[n - 1] if n - 1 < len(names) else ""))
        paints = [s.strip() for s in (args.paint or "").split(",")]
        for i, pod in enumerate(self.pods):
            p = paints[i] if i < len(paints) else ""
            pod.paint = int(p) if p.isdigit() else i % 8
        self.world = self.build_world()
        scen = os.path.join(self.gf, "Scenarios", self.args.scenario)
        self.map_objects = [(o[2], o[3], o[0]) for o in mapsend.objects(scen)]
        # Red Planet: its scoring zones (class 15 lines), the CPU racers' goals.
        self.zones = []
        self.zone_r = []
        self.doors = []         # (x, y, heading): class 14, rpnav.py
        self.door_ids = getattr(self, "door_ids", {})      # (x, y) -> its thing (build_world)
        self.door_state = {}    # thing -> (open 0..1, opening +1/-1, when): its owner's DC
        self.nav = None
        self.ahead = 4
        self.learned = set()    # cells made wall where racers stuck (learn_block)
        # BattleTech 3.0: what fighting on this map has taught the CPU
        # pilots (btlearn.py), kept from match to match in
        # battletech\learn\<map>.json (HUB_LEARN_DIR, HUB_LEARN=0, HUB_LEARN_FREEZE=1).
        self.btlearn = None
        if os.environ.get("HUB_OBJTYPE") != "12" and os.environ.get("HUB_LEARN", "1") != "0":
            try:
                import btlearn
                ld = os.environ.get("HUB_LEARN_DIR") or os.path.join(HERE, "..", "learn")
                self.btlearn = btlearn.MapLearn(os.path.join(ld, self.args.scenario.replace("'", "") + ".json"))
                print("hub: learning for %s: %d matches" % (self.args.scenario, self.btlearn.matches), flush=True)
            except Exception as e:
                print("hub: no learning: %s" % e, flush=True)
        if os.environ.get("HUB_OBJTYPE") == "12":
            try:
                import rpnav
                self.nav = rpnav.Nav(self.gf, self.args.scenario)
                self.ahead = max(2, int(80.0 / rpnav.CELL))     # (look 80 m down the route)
                self.nav.cell_m = rpnav.CELL
            except Exception as e:     # (the racers drive straight at the zones)
                print("hub: no route map for the CPU racers: %s" % e, flush=True)
            # What racing here has taught them (rplearn.py), kept from race to
            # race: redplanet\learn\<track>.json (HUB_LEARN_DIR elsewhere;
            # HUB_LEARN=0 neither reads nor writes i;
            # HUB_LEARN_FREEZE=1 reads it and writes nothing).
            self.learn = None
            if os.environ.get("HUB_LEARN", "1") != "0":
                try:
                    import rplearn
                    ld = os.environ.get("HUB_LEARN_DIR") or os.path.join(HERE, "..", "learn")
                    self.learn = rplearn.TrackLearn(os.path.join(ld, self.args.scenario.replace("'", "") + ".json"))
                    print("hub: learning for %s: %d races, %d cells" % (self.args.scenario, self.learn.races,
                                                                       len(self.learn.cells)), flush=True)
                except Exception as e:
                    print("hub: no learning: %s" % e, flush=True)
            for line in open(scen, "rb").read().decode("mac-roman", "replace").replace(chr(13), chr(10)).split(chr(10)):
                f = line.split()
                if len(f) >= 4 and f[0] == "15":
                    self.zones.append((float(f[2]), float(f[3])))
                    try:     # (its radius, the line's last number: 500 on every track)
                        self.zone_r.append(float(f[-1]) if float(f[-1]) > 0 else 300.0)
                    except ValueError:
                        self.zone_r.append(300.0)
                elif len(f) >= 7 and f[0] == "14":
                    try:
                        self.doors.append((float(f[2]), float(f[3]), float(f[5])))
                    except ValueError:
                        pass
        # The way round it (rpdrive.py): the real walls, a line past them.
        self.course = None
        if os.environ.get("HUB_OBJTYPE") == "12" and os.environ.get("HUB_RP_DRIVE", "1") != "0":
            try:
                import rpdrive
                t = time.time()
                track = rpdrive.Track(self.gf, self.args.scenario)
                if getattr(self, "learn", None) and self.rp_skill()["hazards"]:
                    track.caution = self.learn.caution()
                course = rpdrive.Course.kept(track, track.first_zone(), os.environ.get("HUB_LINES_DIR") or os.path.join(HERE, "..", "lines"))
                if course.legs:
                    self.course = course
                print("hub: the CPU racers' line: %d of %d zones, %d legs, %.1f s" % (
                    len(course.gates), len(track.zones), len(course.legs), time.time() - t), flush=True)
            except Exception as e:      # (they drive by the route map, as before)
                print("hub: no racing line: %s" % e, flush=True)
        if self.nav:
            # Every zone's routes now, while the pods boot - a second or two
            # each, which mid-race would stall the relay.
            t = time.time()
            for z in self.zones:
                self.nav.distances(z)
            print("hub: routes to %d zones planned in %.1f s" % (len(self.zones), time.time() - t), flush=True)
        for i, pod in enumerate(self.pods):
            pod.zone = i
            # A racer sets off the way its start line faces: its first zone
            # the one most nearly ahead (heading 0 is -y, 90 +x). Sent the
            # other way, a racer met the track's end wall behind the line.
            drop = getattr(pod, "drop", None)
            if self.zones and drop:
                facing, x, y = drop[0], drop[1], drop[2]
                def off(z):
                    h = math.degrees(math.atan2(z[0] - x, -(z[1] - y))) % 360.0
                    return abs((h - facing + 540.0) % 360.0 - 180.0)
                pod.zone = min(range(len(self.zones)), key=lambda k: off(self.zones[k]))
        self.bounds = console_view.world_bounds(self.map_objects)
        self.console = None
        self.t0 = time.time()

    def clock(self):
        return time.time()

    # -- the game the console would start --------------------------------

    def build_world(self):
        scen = os.path.join(self.gf, "Scenarios", self.args.scenario)
        text = open(scen, "rb").read().decode("mac-roman", "replace").replace("\r", "\n")
        drops = []
        for line in text.split("\n"):
            f = line.split()
            if len(f) == 5 and f[4] == "-1":
                drops.append([float(v) for v in f[:4]])
        # +0x30 goes straight to the game's options word (0x02193C10, the
        # 0xE5 handler at 0x0210E212). Its lowest bit is heat: with it, each
        # Mech as it drops schedules the overheat routine (0x021352B2) ten
        # seconds on, and that routine every second after - BattleTech's heat
        # scale (0x02179760): SHUTDOWN IN n SECONDS from heat 12, the
        # override code on the keypad, AMMO BAY FIRE from 16. Off, heat is
        # kept and does nothing - as every game here ran until --heat.
        options = 1 if self.args.heat else 0
        world = [pkt(0xE5, 0x60, [(0x30, ">l", options),
                                  (0x3C, ">l", int(os.environ.get("HUB_GAME_HUNDREDTHS", "600000"))), (0x40, ">l", self.args.env),
                                  (0x44, ">l", self.args.range_near if self.args.range_near >= 0 else self.args.range),
                                  (0x48, ">l", self.args.range)]),
                 addressed(bytes.fromhex(mapsend.reset_world()), 0)]
        spots = self.arena(scen) if self.args.arena else None
        for pod in self.pods:
            if spots:
                facing, x, y = spots[pod.node - 1]
            else:
                facing, x, y, dz = drops[(pod.node - 1) % len(drops)]
            # The Mech belongs to its pod: +0x08 is the owner word, and a hit
            # on a Mech another pod owns is sent to that pod as 0xBA.
            pod.drop_z = float(os.environ.get("HUB_Z", "5.4")) if not os.environ.get("HUB_Z_DROP") else dz
            pod.drop = (facing, x, y, pod.drop_z)
            pod.mech_pkt = self.vehicle_pkt(pod, x, y, facing)
            world.append(pod.mech_pkt)
            m = self.mechs[pod.node] = Mech(pod.node)
            m.x, m.y, m.heading = x, y, facing
        nmap = 0
        self.door_ids = {}
        for o in mapsend.objects(scen):
            # (HUB_DOOR_OWNER=n: the doors are pod n's, which runs their
            # timers - they open and shut; else nobody's, standing open.)
            owner = int(os.environ.get("HUB_DOOR_OWNER", "0")) if o[0] == 14 else 0
            if o[0] == 14:
                self.door_ids[(round(o[2]), round(o[3]))] = 11 + nmap
            world.append(addressed(bytes.fromhex(mapsend.create(11 + nmap, *o)), owner))
            nmap += 1
        # A pod allocates a thing - a shot, an effect - only from a free slot
        # whose owner word is its own address (0x0214C57E), and a fresh arena
        # owns nothing. The console hands each pod a pool with class 0 0xE4s
        # (the arm at 0x0213CFB2). Each pod's range is reserved in its own
        # arena only, so no two pods number their shots alike. Slots from
        # 944 up are treated specially by that arm, so the pools stay below.
        first = 11 + nmap
        per = max(4, min(40, (944 - first) // max(1, len(self.pods))))
        for pod in self.pods:
            lo = first + per * (pod.node - 1)
            pod.pool = [addressed(pkt(0xE4, 0x40, [(0x0E, ">l", 0), (0x12, ">l", n)]),
                                  pod.node)
                        for n in range(lo, min(lo + per, 944))]
        return world

    def arena(self, scen):
        """Open ground: the point on a coarse grid farthest from any map
        object, and the pods on a ring round it facing in. Drop points are in
        bases, and a base's walls stop shots."""
        objs = [(o[2], o[3]) for o in mapsend.objects(scen)]
        xs = [x for x, _ in objs]
        ys = [y for _, y in objs]
        best, at = -1.0, (0.0, 0.0)
        # Only the middle of the map: the edges are open because nothing is
        # there at all, and the game may not be played there.
        x0, x1 = min(xs), max(xs)
        y0, y1 = min(ys), max(ys)
        mx, my = (x1 - x0) * 0.2, (y1 - y0) * 0.2
        for gx in range(int(x0 + mx), int(x1 - mx), 25):
            for gy in range(int(y0 + my), int(y1 - my), 25):
                d = min((gx - x) ** 2 + (gy - y) ** 2 for x, y in objs)
                if d > best:
                    best, at = d, (gx, gy)
        cx, cy = at
        r = min(self.args.ring, math.sqrt(best) * 0.7)
        print("hub: open ground at (%.0f, %.0f), nothing within %.0f; ring %.0f"
              % (cx, cy, math.sqrt(best), r))
        spots = []
        n = len(self.pods)
        for i in range(n):
            a = 2 * math.pi * i / n
            x, y = cx + r * math.sin(a), cy - r * math.cos(a)
            # Heading h walks along (sin h, -cos h): face the centre.
            face = math.degrees(math.atan2(cx - x, -(cy - y))) % 360.0
            spots.append((face, x, y))
        return spots

    def start(self, pod):
        welcome = self.world[0]
        if os.environ.get("HUB_OBJTYPE") == "12" and getattr(pod, "drop", None):
            # The welcome's +0x4C..+0x58 are where a wrecked racer is put
            # back (0x0210E1F4 files them at 0x02193C2C; the revive,
            # 0x0214F6B2, takes them): heading, x, y, z. Left 0, a racer
            # came back at the map's origin - inside a wall on some tracks,
            # wrecked again at once. Its own place on the start line.
            b = bytearray(bytes.fromhex(welcome) if isinstance(welcome, str) else welcome)
            off = 1 if b[0] != 0xE5 else 0      # (in case of a leading kind byte)
            struct.pack_into(">ffff", b, off + 0x4C, *pod.drop)
            welcome = bytes(b) if not isinstance(self.world[0], str) else b.hex()
        pod.outbox = ([addressed(welcome, pod.node)] + self.world[1:] +
                      pod.pool)
        name = os.environ.get("HUB_MISSION", "B1_BattleTech_1").encode()
        if os.environ.get("HUB_MISSION_THING"):
            # The mission first: 0xED to a class 19 entity, the script's name
            # at +0x0A. The player's link after it, so the viewer is the pod's
            # own vehicle (0xED leaves [0x0218AEE4] on the last thing linked).
            pod.outbox.append(addressed(pkt(0xED, 0x40, [
                (0x0A, "16s", name), (0x32, ">l", int(os.environ["HUB_MISSION_THING"]))]), pod.node))
        if os.environ.get("HUB_MISSION2") and os.environ.get("HUB_MISSION_THING2"):
            # A second script on a second class 19 (the console's own setup,
            # Game_Setup, ran R1_Red_Planet_1 on 9 and R2_Red_Planet_2 on 10).
            pod.outbox.append(addressed(pkt(0xED, 0x40, [
                (0x0A, "16s", os.environ["HUB_MISSION2"].encode()),
                (0x32, ">l", int(os.environ["HUB_MISSION_THING2"]))]), pod.node))
        pod.outbox.append(addressed(pkt(0xED, 0x40, [
            (0x0A, "16s", self.link_name(pod)), (0x32, ">l", pod.node)]), pod.node))
        pod.started = time.time()
        print("hub: pod %d said hello at %.1f s; sending %d packets" % (pod.node, time.time() - self.t0, len(pod.outbox)), flush=True)

    # -- processes -------------------------------------------------------

    def launch(self):
        for pod in self.pods:
            if pod.remote:
                print("hub: seat %d waits for a cockpit on another PC (--net-node %d)" % (pod.node, pod.node))
                continue
            self.launch_one(pod)

    def relaunch(self, pod, now):
        """A CPU racer whose pod has stopped racing - alive, but its racer
        silent - is started again from cold, and joins as it did at first."""
        if getattr(self, "learn", None):
            self.learn.forget(pod.node)      # (its trail ends here: put back is no pass)
        print("hub: pod %d's racer has gone quiet; starting that pod again" % pod.node, flush=True)
        if pod.proc:
            pod.proc.kill()
            try:
                pod.proc.wait(5)
            except subprocess.TimeoutExpired:
                pass
        pod.addr, pod.down, pod.respawn_at, pod.swept, pod.moded = None, False, 0.0, 0, 0
        pod.started = now
        self.mechs.pop(pod.node, None)
        self.launch_one(pod, append=True)

    def launch_one(self, pod, append=False):
        if True:
            exe = "cockpit.exe" if pod.human else "battlepod.exe"
            cmd = [os.path.join(self.args.bin or os.path.join(ROOT, "build"), exe),
                   os.path.join(self.gf, "Full_Load_3_0")] + POD_ARGS + [
                   "--net", "127.0.0.1:%d" % self.args.port,
                   "--net-node", str(pod.node)]
            cmd += ["--live-pod"] if pod.human else ["--realtime"]
            if self.args.heat and not pod.human:
                cmd += ["--auto-override"]      # a CPU pilot types its own override code
            cmd += self.args.pod_args.split()
            if pod.human:
                cmd += self.args.human_args.split()
            logs = self.args.logs or os.path.join(ROOT, "build")
            os.makedirs(logs, exist_ok=True)
            pod.log = open(os.path.join(logs, "pod%d.log" % pod.node), "a" if append else "w")
            pod.proc = subprocess.Popen(cmd, stdout=pod.log, stderr=subprocess.STDOUT,
                                        cwd=ROOT, creationflags=getattr(subprocess, "CREATE_NO_WINDOW", 0)
                                        if not pod.human else 0)

    def stop(self):
        # Ask first: a pod told to quit ends its run and prints its report.
        for pod in self.pods:
            # A person elsewhere leaves when they choose - unless the
            # battle is the centre's (--end-remote): then their cockpits end too.
            # A timed race that has finished ends theirs too: there is no
            # more race to stay for.
            if not pod.remote or self.args.end_remote or getattr(self, "ended_at", 0):
                self.send(pod, b"Q", b"")
        for pod in self.pods:
            if pod.proc:
                try:
                    pod.proc.wait(10)
                except subprocess.TimeoutExpired:
                    pod.proc.kill()

    # -- the wire --------------------------------------------------------

    def send(self, pod, kind, data):
        if pod.addr:
            self.sock.sendto(kind + data, pod.addr)

    def receive(self):
        while True:
            try:
                data, addr = self.sock.recvfrom(65536)     # (a pod's view, for a spectator: up to 60 KB)
            except (BlockingIOError, ConnectionResetError):
                return
            if not data:
                continue
            kind = data[:1]
            if kind == b"H" and len(data) >= 2:
                pod = self.pod(data[1])
                if pod and not pod.addr:
                    pod.addr = addr
                    self.start(pod)
                if pod:
                    self.send(pod, b"A", b"")         # heard you
            elif kind == b"P" and len(data) > 2:
                self.from_pod(self.pod_at(addr), data[1], data[2:])
            elif kind == b"V" and len(data) > 2:
                # A pod's view, asked for (spectate): to each pod watching it.
                src = self.pod(data[1])
                for pod in self.pods:
                    if src and pod.down and getattr(pod, "watching", None) is src:
                        self.send(pod, b"V", data[2:])
            elif kind == b"T" and len(data) >= 5:
                # A 3.0 pod's heat, once a second: its Mech's +0x98 and
                # whether a shutdown's override code is pending.
                pod = self.pod(data[1])
                if pod:
                    pod.heat, pod.heat_pending, pod.heat_at = (data[2] << 8) | data[3], bool(data[4]), time.time()
                    if len(data) >= 7:              # the torso's tip, degrees x 10 (+0x100)
                        pod.pitch = struct.unpack_from(">h", data, 5)[0] / 10.0
                    if len(data) >= 9:              # its twist, degrees x 10 (+0xFC)
                        pod.twist = struct.unpack_from(">h", data, 7)[0] / 10.0
                    if len(data) >= 11:             # what is under its crosshair (+0x67C), 0 for nothing
                        pod.xhair = struct.unpack_from(">H", data, 9)[0]
                        pod.xhair_at = time.time()

    def pod(self, node):
        return next((p for p in self.pods if p.node == node), None)

    def pod_at(self, addr):
        return next((p for p in self.pods if p.addr == addr), None)

    def from_pod(self, src, node, packet):
        """Route what a pod sent. Node 0xFE is the hub: a broadcast, for
        every other pod. Any other node is one pod - a hit on its Mech, say.
        A pod also forwards broadcasts it received, as a router would; those
        carry someone else's address as their origin at [4..5], and are
        dropped, or the pods would pass them round for ever."""
        op = packet[0]
        if src and len(packet) > 5 and (packet[4], packet[5]) != (1, src.node):
            self.forwards += 1
            return
        if src:
            src.ops[op] = src.ops.get(op, 0) + 1
        if op == 0xBA and src:
            self.dealt[src.node] = self.dealt.get(src.node, 0) + 1
        if op == 0xBA and src and getattr(src, "press_kind", None):
            # (HUB_AIMSTATS: a hit, credited to the shooter's last press)
            k = src.press_kind
            self.aimstats[k] = self.aimstats.get(k, [0, 0])
            self.aimstats[k][1] += 1
        if op == 0xBA and len(packet) >= 0x20 and self.damage != 1.0:
            # A hit on a Mech another pod owns: the shooter's pod sends the
            # owner the target (+0x08), the shooter (+0x0C), where it struck
            # (+0x10, three floats) and the damage (+0x1C, an integer - 220
            # for an Auto Fire Cannon round). The owner applies it and says
            # where, in 0xEA. --damage scales it on the way: every weapon,
            # every pod, the remote ones too.
            packet = bytearray(packet)
            dmg, = struct.unpack_from(">l", packet, 0x1C)
            struct.pack_into(">l", packet, 0x1C, max(0, int(round(dmg * self.damage))))
            packet = bytes(packet)
        if op == 0xEA and len(packet) >= 0x18:
            thing, shooter, loc = struct.unpack_from(">lll", packet, 0x08)
            key = (src.node if src else 0, thing)
            self.hits[key] = self.hits.get(key, 0) + 1
            # (when each Mech was hit, from any report: how hard it is
            # pressed, for the CPU pilots)
            self.hit_times.setdefault(thing, []).append(time.time())
            if shooter != thing:
                self.last_hit[thing] = (shooter, time.time())
                if 0 < shooter < 64:
                    self.dealt_ea[shooter] = self.dealt_ea.get(shooter, 0) + 1
                ms, mv = self.mechs.get(shooter), self.mechs.get(thing)
                sp = next((q for q in self.pods if q.node == shooter), None)
                if self.btlearn and ms and mv and loc != -1:
                    self.btlearn.hit(sp.vehicle if sp else None, math.hypot(ms.x - mv.x, ms.y - mv.y),
                                     (ms.x, ms.y), (mv.x, mv.y))
            if loc == -1 and self.btlearn and self.mechs.get(thing):
                self.btlearn.death((self.mechs[thing].x, self.mechs[thing].y))
            if loc == -1:
                print("hub: thing %d destroyed, credited to %d" % (thing, shooter), flush=True)
                self.kills.append((time.time() - self.t0, thing, shooter))
        if op == 0xED and src and time.time() - src.started > self.args.settle:
            # A pod relinks its pilot when its Mech is destroyed.
            print("hub: pod %d's Mech is down at %.0f s" % (src.node, time.time() - self.t0),
                  flush=True)
            if self.btlearn and self.mechs.get(src.node) and not src.down:
                self.btlearn.death((self.mechs[src.node].x, self.mechs[src.node].y))     # (where it fell)
            self.kills.append((time.time() - self.t0, src.node, 0))
            if self.args.respawn > 0:
                src.respawn_at = time.time() + self.args.respawn
            # The pod does not always say who destroyed it: whoever hit it
            # last, in the last 15 s, is credited.
            by, at = self.last_hit.get(src.node, (0, 0.0))
            if by and by != src.node and time.time() - at < 15:
                self.kills.append((time.time() - self.t0, src.node, by))
            src.down = True
        if (op == 0xD4 and os.environ.get("HUB_OBJTYPE") == "12" and len(packet) >= 0x14
                and getattr(self, "race_from", 0) and time.time() - self.race_from > 3.0
                and not getattr(self, "ended_at", 0)):
            # A racer wrecked (0x0214F610): it at +0x08, who did it at +0x0C
            # (0 for a wall). Counted for the standings and the careers.
            victim, killer = struct.unpack_from(">ll", packet, 0x08)
            vp = next((q for q in self.pods if q.node == victim), None)
            kp = next((q for q in self.pods if q.node == killer), None)
            if vp:
                vp.wrecks = getattr(vp, "wrecks", 0) + 1
            if kp and kp is not vp:
                kp.wrecked = getattr(kp, "wrecked", 0) + 1
        if (op == 0xD4 and os.environ.get("HUB_OBJTYPE") == "12" and src and not src.down
                and time.time() - src.started > self.args.settle):
            # A racer out of the race - off the track, wrecked - is parked at
            # the origin and its pod sends D4 every five seconds or so, asking
            # to be put back. Every pod also sends one D4 as its race begins,
            # so it is the second within a few seconds that means out.
            t = time.time()
            # (HUB_RESPAWN_ON_TRACK: a racer that has been going - it has a
            # trail - is not starting, so its D4 is a crash, and it goes back
            # where it was going well. Off by default: a racer wedged in a
            # wall, built again, hung its pod. The pod's own reset puts it
            # at the origin, and it drives on from there.)
            on_track = os.environ.get("HUB_RESPAWN_ON_TRACK") and len(getattr(src, "trail", [])) >= 2
            if t - getattr(src, "d4_at", 0) < 12.0 or on_track:
                print("hub: pod %d's racer is out at %.0f s" % (src.node, t - self.t0), flush=True)
                self.kills.append((t - self.t0, src.node, 0))
                src.down = True
                src.respawn_at = t + (self.args.respawn if self.args.respawn > 0 else 1.0)
                src.d4_at = 0
            else:
                src.d4_at = t
        if op in (0xE2, 0xED) and self.args.debug:
            print("hub: pod %s sent %s" % (src.node if src else "?",
                  " ".join("%02X" % b for b in packet[:0x40])), flush=True)
        if os.environ.get("HUB_PKTLOG"):
            with open(os.environ["HUB_PKTLOG"], "a") as f:
                f.write("%.2f %d %s %d\n" % (time.time() - self.t0, src.node if src else 0, packet.hex(), node))
        if op == 0xD6 and len(packet) >= 0x3C and os.environ.get("HUB_OBJTYPE") == "12":
            # A racer's report (0x0214F3F2): the racer at +0x10, its place
            # at +0x14, and at +0x38 its score (racer +0xDC) - the game's own
            # points, 500 for a kill and less 500 for a wreck (0x02152040).
            thing, = struct.unpack_from(">l", packet, 0x10)
            score, = struct.unpack_from(">f", packet, 0x38)
            m = self.mechs.setdefault(thing, Mech(thing))
            if math.isfinite(score) and abs(score) < 1e7:
                m.score = score
        if op == 0xDC and len(packet) >= 0x14 and self.door_ids:
            # A thing's state from its owner (0x0213E6DA): a door's at +0x10,
            # 0 shut to 1 open. Kept, with which way it is going, for the
            # CPU racers to time the door by.
            thing, = struct.unpack_from(">l", packet, 0x08)
            if thing in self.door_ids.values():
                v, = struct.unpack_from(">f", packet, 0x10)
                old = self.door_state.get(thing)
                way = (1 if v > old[0] else -1 if v < old[0] else old[1]) if old else 1
                self.door_state[thing] = (v, way, time.time())
        if op == 0xDD and len(packet) >= 0x1C:
            # Red Planet's position broadcast: the racer at +0x0C, x y z from
            # +0x10, its velocity at +0x1C. Heading is the way it is going
            # (the last one while it stands).
            thing, = struct.unpack_from(">l", packet, 0x0C)
            x, y, z, vx, vy = struct.unpack_from(">fffff", packet, 0x10)
            m = self.mechs.setdefault(thing, Mech(thing))
            m.speed = math.hypot(vx, vy) / 360.0
            m.vx, m.vy, m.vz = vx, vy, struct.unpack_from(">f", packet, 0x24)[0]
            m.z = z
            if os.environ.get("HUB_ZLOG"):
                print("  z %d %.1f %.1f %.1f" % (thing, x, y, z), flush=True)
            # +0x30: the way its nose points, degrees - not the way it is
            # going, which a hovercraft drifts from by 30 in a hard turn.
            m.heading = struct.unpack_from(">f", packet, 0x30)[0] % 360.0
            if self.zones and m.seen:
                # The race as the hub scores it: each racer's next scoring
                # zone in turn, passed within 150, and the distance it has
                # covered - for the places when the time runs out.
                m.dist = getattr(m, "dist", 0.0) + min(50.0, math.hypot(x - m.x, y - m.y))
                nz = getattr(m, "next_zone", (thing - 1) % len(self.zones))
                zx, zy = self.zones[nz % len(self.zones)]
                if math.hypot(x - zx, y - zy) < self.zone_r[nz % len(self.zones)]:
                    m.zones_passed = getattr(m, "zones_passed", 0) + 1
                    nz += 1
                m.next_zone = nz
            if not getattr(self, "race_from", 0):
                self.race_from = time.time()
                print("hub: the first racer moved at %.1f s" % (self.race_from - self.t0), flush=True)
            m.x, m.y, m.z, m.seen = x, y, z, time.time()
            # Where each racer has been going well, every second (a person's
            # too): where it is put back after a wreck (restart_follow).
            tp = next((q for q in self.pods if q.node == thing), None)
            if tp and m.speed * 360.0 > 15.0 and m.seen - getattr(tp, "trail_at", 0) > 1.0:
                tp.trail = (getattr(tp, "trail", []) + [(x, y)])[-8:]
                tp.trail_at = m.seen
        if op == 0xEC and len(packet) >= 0x24:
            thing, = struct.unpack_from(">l", packet, 0x08)
            x, y, z, h, _fc, sp = struct.unpack_from(">ffffff", packet, 0x0C)
            m = self.mechs.setdefault(thing, Mech(thing))
            t = time.time()
            if m.seen and 0.03 < t - m.seen < 1.0:
                # (its velocity in metres a second, smoothed: what the CPU
                # pilots lead it by)
                dt = t - m.seen
                m.vx = 0.6 * getattr(m, "vx", 0.0) + 0.4 * (x - m.x) / dt
                m.vy = 0.6 * getattr(m, "vy", 0.0) + 0.4 * (y - m.y) / dt
            m.x, m.y, m.z, m.heading, m.speed, m.seen = x, y, z, h, sp, t
        if op in CONSOLE_OPS:
            return
        if node == 0xFE:
            for pod in self.pods:
                if pod is not src and pod.addr:
                    self.send(pod, b"P", packet)
        else:
            dest = self.pod(node)
            if dest and dest is not src:
                self.send(dest, b"P", packet)
                self.unicast += 1
        self.relayed += 1

    def learn_tick(self, now):
        """Every racer, CPU or person, as it goes: what rplearn keeps."""
        bl = getattr(self, "btlearn", None)
        if bl:
            # each 'Mech's time at its distance from the nearest foe
            dt = now - getattr(self, "bl_tick", now)
            self.bl_tick = now
            if 0 < dt < 0.5:
                down = {q.node for q in self.pods if q.down}
                for pod in self.pods:
                    m = self.mechs.get(pod.node)
                    if not m or pod.down or now - m.seen > 1.0:
                        continue
                    ds = [math.hypot(o.x - m.x, o.y - m.y) for t, o in self.mechs.items()
                          if t != pod.node and 0 < t < 64 and t not in down and now - o.seen < 1.0]
                    if ds and min(ds) < 400.0:
                        bl.engaged(pod.vehicle, min(ds), dt)
        lr = getattr(self, "learn", None)
        if not lr or not getattr(self, "race_from", 0) or getattr(self, "ended_at", 0):
            return
        for pod in self.pods:
            m = self.mechs.get(pod.node)
            if m and m.seen and now - m.seen < 1.0 and hasattr(m, "score"):
                lr.observe(pod.node, now, m.x, m.y, m.speed * 360.0, m.score)

    def rp_skill(self, pod=None):
        k = int(getattr(self.args, "rp_skill", 2) or 2)
        if pod is not None and pod.human and os.environ.get("HUB_RP_SKILL_HUMAN"):
            k = int(os.environ["HUB_RP_SKILL_HUMAN"])     # (testing: a CPU-driven cockpit as the person)
        return RP_SKILLS.get(k, RP_SKILLS[2])

    def best_person(self):
        """The best score among the people racing (None: no person)."""
        sc = [getattr(self.mechs.get(q.node), "score", None) for q in self.pods if q.human]
        sc = [x for x in sc if x is not None]
        return max(sc) if sc else None

    def flush(self):
        """Console packets go out a few at a time; a burst of nine hundred
        datagrams would overrun the pod's socket buffer."""
        for pod in self.pods:
            for p in pod.outbox[:40]:
                self.send(pod, b"P", p)
            del pod.outbox[:40]

    # -- CPU pilots ------------------------------------------------------

    def door_pace(self, now):
        """For rpdrive's Driver: how fast to come at a door that opens and
        shuts, so as to be there with it open - full speed if it will be,
        slower to come as it opens, or stopped short."""
        def pace(a, b, metres, v, there=None):
            # (there: it will be so many seconds, and slow as it goes through)
            for d in self.doors:
                if (a[1] - d[1]) * (b[1] - d[1]) > 0 or abs(a[0] - d[0]) > 70.0:
                    continue
                st = self.door_state.get(self.door_ids.get((round(d[0]), round(d[1]))))
                # its leaves are 15 m thick, on one side or the other
                metres -= 19.0
                if not st or metres < -19.0:
                    return None
                at0, way, seen = st
                def wide(t):        # (a tenth a second, back at either end)
                    u = (at0 + way * 0.1 * (t + now - seen)) % 2.0
                    return 2.0 - u if u > 1.0 else u
                if there is not None:
                    return None if min(wide(there), wide(there + 1.5), wide(there + 3.0)) > 0.45 else 0.0
                gain = max(3.0, 12.0 - 0.17 * v)
                through = (math.sqrt(v * v + 76.0 * gain) - v) / gain
                if metres < 0.0:    # (at its leaves: on, or wait there if it only came to a stop)
                    return None if v > 15.0 or min(wide(0.3), wide(through)) > 0.5 else 0.0
                # the first moment it could be there with the door open
                # enough, and still so as it goes through
                t = soonest = (math.sqrt(v * v + 2.0 * gain * metres) - v) / gain
                while min(wide(t), wide(t + through), wide(t * 1.15 + through)) < 0.5 and t < soonest + 20.0:
                    t += 0.25
                if t - soonest < 0.3:
                    return None
                # (slower than that needs, so as to come at it faster)
                return 0.75 * max(0.0, metres - 6.0) / t
            return None
        return pace

    def race(self, pod, me, now):
        """A CPU racer's hands (rpdrive.py): the controls it wants, sent."""
        import rpdrive
        if now - me.seen > 1.0 or not hasattr(me, "vx"):
            return
        dr = getattr(pod, "driver", None)
        if not dr:
            lane = 1.0 + (pod.node * 5) % 4 * 3.0       # (right of the line: others come the other way)
            sk = self.rp_skill(pod)
            dr = pod.driver = rpdrive.Driver(self.course.fit(pod.vehicle), lane=lane, craft=pod.vehicle, pace=sk["pace"],
                                             corner=sk["corner"], noise=sk["wander"], seed=pod.node)
        others = [(m.x, m.y, getattr(m, "vx", 0.0), getattr(m, "vy", 0.0)) for t, m in self.mechs.items()
                  if t != pod.node and 0 < t < 64 and now - m.seen < 1.0]
        # Put back after a wreck: a new line from there, and the mode again
        # (a racer built anew is in its basic one).
        last = getattr(pod, "was_at", None)
        if last and math.hypot(me.x - last[0], me.y - last[1]) > 60.0:
            pod.driver = dr = dr.again()
            pod.mode_at = now + 0.5
            pod.in_reverse, pod.sent, pod.felt, pod.wheld = False, None, None, {}
        pod.was_at = (me.x, me.y)
        if getattr(pod, "mode_at", 0) and now > pod.mode_at:
            pod.mode_at = 0
            self.send(pod, b"R", rio([0xB1, 0x30]) + rio([0xB0, 0x30]))
        # Ahead of its share of the best person's score it eases off; and a
        # hunter with a weapon goes for a person near and ahead.
        sk = self.rp_skill(pod)
        best = self.best_person() if sk.get("share") else None
        dr.ease = 0.75 if best is not None and getattr(me, "score", 0) > sk["share"] * max(best, 1000) else 1.0
        dr.prey = None
        if sk.get("hunt") and RP_WEAPONS.get(pod.vehicle) and os.environ.get("HUB_RP_WEAPONS", "1") != "0":
            near = [(math.hypot(m.x - me.x, m.y - me.y), m.x, m.y) for q in self.pods if q.human
                    for m in [self.mechs.get(q.node)] if m and now - m.seen < 1.0]
            dr.prey = min(near)[1:] if near and min(near)[0] < 150.0 else None
        c = dr.tick(now, me.x, me.y, me.z, me.vx, me.vy, me.vz, me.heading, self.door_pace(now), others)
        # Only what changed, and all of it again twice a second: a pod's
        # serial line is 9600 baud, and a flood of levers comes late.
        sent = getattr(pod, "sent", None)
        if sent is None or now - pod.sent_at > 0.5:
            sent, pod.sent_at = {}, now
        pod.sent = sent
        out = b""
        # Reverse is a toggle: a press puts it in, the next takes it out. A
        # press can go astray, so which it is in is also felt: full throttle
        # for a third of a second and the push the wrong way - as hard as the
        # thrust is, no harder: that was a wall.
        h = math.radians(me.heading)
        fwd = me.vx * math.sin(h) - me.vy * math.cos(h)
        felt = getattr(pod, "felt", None)
        rev = getattr(pod, "in_reverse", False)
        full, pod.full = getattr(pod, "full", False), c["throttle"] > 0x300 and abs(c["stick"]) < 60 and not c["pedal"]
        if not felt or not full or now - getattr(pod, "rev_at", 0) < 0.4:
            pod.felt = (now, fwd)
        elif now - felt[0] > 0.35:
            push = (fwd - felt[1]) / (now - felt[0]) + rpdrive.DRAG * fwd
            if 6.0 < abs(push) < 20.0 and (push < 0) != rev:
                rev = pod.in_reverse = not rev
            pod.felt = (now, fwd)
        if rev != c["reverse"] and now - getattr(pod, "rev_at", 0) > 0.3:
            pod.in_reverse, pod.rev_at = c["reverse"], now
            out += rio([0xB1, 0xA8]) + rio([0xB0, 0xA8])
        for k, val in ((0xA0, c["throttle"]), (0xA4, c["stick"]), (0xA3, c["pull"]),
                       (0xA1, max(0, -c["pedal"])), (0xA2, max(0, c["pedal"]))):
            was = sent.get(k)
            if was is None or abs(val - was) > 6 or (val == 0) != (was == 0):
                sent[k] = val
                out += rio([0xC0, k, (val >> 8) & 0xFF, val & 0xFF])
        out += self.weapons(pod, me, now)
        if out:
            self.send(pod, b"R", out)
        if os.environ.get("HUB_STEERLOG"):
            print("  s%d %.2f %.0f %.0f z %.1f h %.0f v %.1f/%.0f err %.0f off %.0f leg %d.%d thr %X st %d pull %d ped %d %s%s" % (
                pod.node, now - self.t0, me.x, me.y, me.z, me.heading, math.hypot(me.vx, me.vy), getattr(dr, "limit", 0),
                getattr(dr, "err", 0), getattr(dr, "off", 0), dr.leg, dr.i, c["throttle"], c["stick"], c["pull"], c["pedal"],
                "R " if c["reverse"] else "", dr.why), flush=True)
            for d in self.doors:
                if math.hypot(me.x - d[0], me.y - d[1]) < 60.0:
                    st = self.door_state.get(self.door_ids.get((round(d[0]), round(d[1]))))
                    print("    door %.0f from %d: %s" % (me.y - d[1], pod.node, st and "%.2f %+d %.2f s ago" % (st[0], st[1], now - st[2])), flush=True)

    def weapons(self, pod, me, now):
        """Weapons. A racer's items sit in slots (racer +0x52 + 0x20 each:
        +0xA2 the kind, +0xAA how many left, masks of the trigger groups
        that fire it): CHUTE, DROP, REARVU, SLIP, BOOST, and on most
        vehicles a weapon - rivet guns (held: they fire every tenth of
        a second); a charge gun - a charge left where the racer is, for
        3 s, that bursts on a racer within 10 m (100 damage): for one
        close behind; drills - a beam at the racer under the crosshair
        within 400 m, its damage by the square of how long the button
        was held, all of it at 4 s (0x021586B6) (table 0x0217A33C; the vehicles'
        loadouts at 0x0217ACB0, 400 bytes each). Button slot*4+1 uses
        a slot whatever the trigger groups say (0x02154336). Since the
        pick queries are answered a shot finds the racer under the
        crosshair, so a CPU racer fires on a racer lined up ahead of it
        in reach. A wreck is 500 to the one who caused it and -500 to
        the wreck. (HUB_RP_WEAPONS=0: never.)"""
        out = b""
        wl = (RP_WEAPONS.get(pod.vehicle) if os.environ.get("HUB_RP_WEAPONS", "1") != "0"
              and self.rp_skill(pod)["weapons"] else None)
        if wl:
            lined = behind = None
            people = {q.node for q in self.pods if q.human}
            order = sorted(self.mechs.items(), key=lambda kv: (self.rp_skill(pod)["weapons"] >= 2 and kv[0] not in people))
            for t2, m2 in order:
                if t2 == pod.node or now - m2.seen > 1.0 or not 0 < t2 < 64:
                    continue
                ddx, ddy = m2.x - me.x, m2.y - me.y
                dd = math.hypot(ddx, ddy)
                if dd < 8.0 or dd > float(os.environ.get("HUB_RP_RANGE", "250")):
                    continue
                bear = math.degrees(math.atan2(ddx, -ddy)) % 360.0
                off = abs((bear - me.heading + 540.0) % 360.0 - 180.0)
                wide = self.rp_skill(pod).get("spray", 1.0)      # (extreme: fires on a looser line - its bursts land more)
                if off < max(1.5, math.degrees(math.atan2(2.5, dd))) * wide and abs(getattr(m2, "z", 0) - getattr(me, "z", 0)) < 6.0:
                    lined = t2
                if dd < 35.0 and off > 150.0:
                    behind = t2
            # the pod's own word for what is under its crosshair (racer
            # +0x3B8 in its 'T' report)
            xh = getattr(pod, "xhair", 0)
            sighted = (time.time() - getattr(pod, "xhair_at", 0) < 0.5 and 0 < xh < 64 and xh != pod.node)
            if sighted:
                lined = lined or xh
            held = getattr(pod, "wheld", {})
            pod.wheld = held
            for slot, kind in wl:
                code = slot * 4 + 1
                if kind == "rivet":
                    if lined and not held.get(slot):
                        out += rio([0xB1, code]); held[slot] = now
                        self.wshots[pod.node] = self.wshots.get(pod.node, 0) + 1
                    elif not lined and held.get(slot):
                        out += rio([0xB0, code]); held[slot] = 0
                elif kind == "charge":
                    if held.get(slot) and now - held[slot] > 0.3:
                        out += rio([0xB0, code]); held[slot] = 0
                    elif behind and not held.get(slot) and now - getattr(pod, "wlast", 0) > 3.0:
                        out += rio([0xB1, code]); held[slot] = now; pod.wlast = now
                        self.wshots[pod.node] = self.wshots.get(pod.node, 0) + 1
                elif kind == "drill":
                    # charged while a racer is in reach, let go when it is
                    # under the crosshair at full charge (or past it)
                    if held.get(slot) and ((sighted and now - held[slot] > 3.9) or now - held[slot] > 6.0):
                        out += rio([0xB0, code]); held[slot] = 0
                        self.wshots[pod.node] = self.wshots.get(pod.node, 0) + 1
                    elif not held.get(slot) and any(
                            0 < t3 < 64 and t3 != pod.node and now - m3.seen < 1.0
                            and math.hypot(m3.x - me.x, m3.y - me.y) < 380.0 for t3, m3 in self.mechs.items()):
                        out += rio([0xB1, code]); held[slot] = now
        return out

    def pilot(self, pod, now):
        me = self.mechs.get(pod.node)
        if not me or pod.down or now - pod.started < self.args.settle:
            return
        # Advanced mode and "stick turns", so the stick steers (buttons 33,
        # 31). Pressed a couple of times in case the first went in while the
        # Mech was still dropping and ignoring its controls.
        if pod.moded < 3 and now - pod.started > self.args.settle + 4 * pod.moded and not os.environ.get("HUB_NOMODE"):
            for b in (0x30,) if self.course else (0x33, 0x31):
                self.send(pod, b"R", rio([0xB1, b]) + rio([0xB0, b]))
            pod.moded += 1
        if self.zones and getattr(pod, "swept", 0) < 7:
            # The racer calibrates its controls from what it has seen
            # (0x02154336 keeps each axis's lowest and highest reading), so a
            # pilot sweeps them end to end first, as a hand on the lever would,
            # and lets go.
            k = pod.swept = getattr(pod, "swept", 0) + 1
            lo = k % 2 == 1
            if k == 7:
                self.send(pod, b"R", rio([0xC0, 0xA0, 0, 0]) + rio([0xC0, 0xA1, 0, 0]) +
                          rio([0xC0, 0xA2, 0, 0]) + rio([0xC0, 0xA3, 0, 0]) + rio([0xC0, 0xA4, 0, 0]))
                return
            self.send(pod, b"R", rio([0xC0, 0xA0] + ([0, 0] if lo else [0x03, 0x40])) +
                      rio([0xC0, 0xA1, 0, 0 if lo else 0x80]) + rio([0xC0, 0xA2, 0, 0 if lo else 0x80]) +
                      rio([0xC0, 0xA3] + ([0xFF, 0x80] if lo else [0, 0x80])) +
                      rio([0xC0, 0xA4] + ([0xFF, 0x80] if lo else [0, 0x80])))
            return
        if self.zones and os.environ.get("HUB_STEERTEST"):
            # Research: each racer holds one channel over, a little throttle.
            ch = 0xA1 + (pod.node - 1) % 4
            out = rio([0xC0, 0xA0, 0x01, 0x80])
            for c in (0xA1, 0xA2, 0xA3, 0xA4):
                out += rio([0xC0, c, 0, 0x80 if c == ch else 0])
            self.send(pod, b"R", out)
            if int(now * 10) % 20 == 0:
                print("  steer %d A%X: at %.0f,%.0f h %.0f v %.1f" % (pod.node, ch & 0xF, me.x, me.y, me.heading, me.speed * 360), flush=True)
            return
        if self.course:
            try:
                self.race(pod, me, now)
            except Exception as e:      # (one racer's trouble is not the others': it starts its line again)
                import traceback
                self.race_errors = getattr(self, "race_errors", 0) + 1
                if self.race_errors <= 5:
                    print("hub: CPU racer %d: %r\n%s" % (pod.node, e, traceback.format_exc()), flush=True)
                pod.driver = None
            return
        if self.zones:
            # A race: through the scoring zones in turn.
            zx, zy = self.zones[pod.zone % len(self.zones)]
            dist = math.hypot(zx - me.x, zy - me.y)
            if dist < self.zone_r[pod.zone % len(self.zones)] * 0.6:
                pod.zone += 1
            # Where it has been going well, every second: where it comes
            # back if it goes out (back_on_track).
            # Down the route to it (rpnav.py: the track's sections), not
            # through the walls between.
            wx, wy = (self.nav.waypoint(me.x, me.y, (zx, zy), self.ahead) if self.nav else None) or (zx, zy)
            # Held to its way: a route whose next point swings round behind the
            # racer from one step to the next (two ways out of a room of much
            # the same length - Kiwis' Karma's bowl by 200,-250) turned it
            # back and forth until it wrecked. A swing of more than 100
            # degrees from the way it was going is not taken for 3 s; the
            # way kept is its last point, while it is still ahead of it.
            # (HUB_RP_HOLDWAY=0: take every swing.)
            if self.nav and os.environ.get("HUB_RP_HOLDWAY", "1") != "0":
                keep = getattr(pod, "way_keep", None)
                bn = math.degrees(math.atan2(wx - me.x, -(wy - me.y)))
                if keep and now - keep[2] < 3.0 and math.hypot(keep[0] - me.x, keep[1] - me.y) > 12.0:
                    bk = math.degrees(math.atan2(keep[0] - me.x, -(keep[1] - me.y)))
                    if abs((bn - bk + 540.0) % 360.0 - 180.0) > 100.0:
                        wx, wy = keep[0], keep[1]
                    else:
                        pod.way_keep = (wx, wy, now)
                else:
                    pod.way_keep = (wx, wy, now)
            # A door ahead (its leaves leave the middle fifty metres): line
            # up on the gap well before it, and ease off until lined up.
            door_slow = door_wait = False
            for d in self.doors:
                ahead = (d[1] - me.y) * (1 if wy > me.y else -1)
                if 0 < ahead < 300 and abs(d[0] - me.x) < 120 and (wy - me.y) * (d[1] - me.y) > 0:
                    gx = d[0] + (-3.0 if abs(d[2] - 180.0) < 1.0 else 3.0)
                    wx, wy = gx, d[1] + (20.0 if wy > me.y else -20.0)
                    door_slow = abs(me.x - gx) > 10.0 and ahead < 200
                    # A door that opens and shuts (it has an owner): how open
                    # it will be when this racer gets there - 0.1 a second,
                    # back at either end. Under 0.6 (a gap under 30 m): wait
                    # short of it.
                    st = self.door_state.get(self.door_ids.get((round(d[0]), round(d[1]))))
                    if st:
                        v, way, at = st
                        eta = ahead / max(5.0, me.speed * 360.0)
                        u = v + way * 0.1 * (eta + now - at)
                        while u > 1.0 or u < 0.0:
                            u = 2.0 - u if u > 1.0 else -u
                        if u < 0.6:
                            door_slow = True
                            if ahead < 90:
                                door_wait = True
                    break
            # An extreme racer with a weapon hunts: a person near and ahead
            # (150 m, 60 degrees) is steered for instead of the route's point.
            hsk = self.rp_skill(pod)
            if hsk.get("hunt") and RP_WEAPONS.get(pod.vehicle) and os.environ.get("HUB_RP_WEAPONS", "1") != "0":
                for q in self.pods:
                    mq = self.mechs.get(q.node)
                    if not q.human or q is pod or not mq or now - mq.seen > 1.0:
                        continue
                    hd = math.hypot(mq.x - me.x, mq.y - me.y)
                    hb = math.degrees(math.atan2(mq.x - me.x, -(mq.y - me.y)))
                    if 15.0 < hd < 150.0 and abs((hb - me.heading + 540.0) % 360.0 - 180.0) < 60.0:
                        wx, wy = mq.x, mq.y
                        break
            dx, dy = wx - me.x, wy - me.y
            want = math.degrees(math.atan2(dx, -dy)) % 360.0
            err = (want - me.heading + 540.0) % 360.0 - 180.0
            # Imprecision: the lower skills steer a little off, a wandering
            # error of some degrees (rookie 8, regular 3, veteran 1).
            sn = hsk.get("noise", 0.0)
            if sn:
                pod.steer_noise = getattr(pod, "steer_noise", 0.0) * 0.95 + random.gauss(0.0, sn * 0.31)
                err += pod.steer_noise
            v = me.speed * 360.0
            # Stuck on a wall: nearly stopped with the throttle open for two
            # seconds. Hard over for a second and a half, then on again.
            # (Not on the grid before the start: it has not moved yet.)
            if v > 5.0:
                pod.rolled = True
            if v < 2.0 and getattr(pod, "rolled", False) and not door_wait:
                pod.slow_since = getattr(pod, "slow_since", 0) or now
            else:
                pod.slow_since = 0
            if pod.slow_since and now - pod.slow_since > 2.0:
                # Hard over, the other way from last time, for longer.
                pod.unstick_until, pod.slow_since = now + 2.5, 0
                pod.unstick_dir = -getattr(pod, "unstick_dir", -1)
                self.learn_block(me)
            # A2 turns the heading up, A1 down (as the Mechs below; seen
            # in a step log: A2 held, the heading grew 50 a second); 0x80
            # is a spin.
            # With the goal nearly behind, keep turning the way it was.
            if abs(err) > 150 and getattr(pod, "turn_dir", 0):
                err = abs(err) * pod.turn_dir
            pod.turn_dir = 1 if err > 0 else -1
            # How fast it is turning now: a racer near standing spins at
            # a hundred degrees a second on full lock and one at speed
            # turns at five, so the lock is the error less the turn
            # already under way - steered, not thrown, onto the line.
            last = getattr(pod, "last_turn", None)
            rate = 0.0
            if last and 0.02 < now - last[1] < 1.0:
                rate = ((me.heading - last[0] + 540.0) % 360.0 - 180.0) / (now - last[1])
            pod.last_turn = (me.heading, now)
            u = 1.4 * err - 0.5 * rate
            turn = min(0x80, int(abs(u)))
            a1, a2 = (0, turn) if u > 0 else (turn, 0)
            # Off the line, ease off: it comes round faster slow than fast.
            throttle = 0x340 if abs(err) < 30 else (0x2A0 if abs(err) < 75 else 0x180)
            # A bend coming (the route 1.5 s ahead, at this speed, off the
            # way it is heading): slow for it in time, as a driver would -
            # the wrecks were mostly a racer too fast at a straight's end.
            if self.nav and v > 15:
                bend = 0.0
                cm = getattr(self.nav, "cell_m", 10.0)
                for m_ahead in (max(40.0, v * 0.75), max(60.0, v * 1.5)):
                    w = self.nav.waypoint(me.x, me.y, (zx, zy), max(2, int(m_ahead / cm)))
                    if w and math.hypot(w[0] - me.x, w[1] - me.y) > 15:
                        h = math.degrees(math.atan2(w[0] - me.x, -(w[1] - me.y))) % 360.0
                        bend = max(bend, abs((h - me.heading + 540.0) % 360.0 - 180.0))
                limit = 22.0 if bend > 35 else 32.0 if bend > 18 else float(os.environ.get("HUB_TOPSPEED", "99"))
                if not self.rp_skill(pod).get("bendbrake", True):
                    limit = float(os.environ.get("HUB_TOPSPEED", "99"))     # (a rookie: into the bends too fast)
                # A step or a ramp here or a second ahead (rpnav's slow
                # ground): over it at a pace it can take.
                # In a narrow way (by a wall or a block, where it is now):
                # a scrape there at speed is a wreck.
                c0 = self.nav.cell(me.x, me.y)
                if 0 <= c0[0] < self.nav.w and 0 <= c0[1] < self.nav.h:
                    i0 = c0[1] * self.nav.w + c0[0]
                    if getattr(self.nav, "side", None) and self.nav.side[i0] or self.nav.edge[i0] >= 3:
                        limit = min(limit, 22.0)
                if hasattr(self.nav, "is_slow"):
                    ah = self.nav.waypoint(me.x, me.y, (zx, zy), max(2, int(max(30.0, v) / cm)))
                    if self.nav.is_slow(me.x, me.y) or (ah and self.nav.is_slow(*ah)):
                        limit = min(limit, 24.0)
                # A wall straight ahead (along the way it is heading, on the
                # route map): slow enough to stop - or turn - short of it. A
                # bump costs points by the speed it is met at (some 15 at
                # 22 m/s, 70 at 35) and enough of them wreck a racer (-500);
                # most were at the end wall of a turn, met too fast.
                decel = float(os.environ.get("HUB_RP_WALLBRAKE", "8") or 0)
                if not self.rp_skill(pod).get("wallbrake", True):
                    decel = 0       # (a rookie: careless of the wall ahead)
                if decel > 0:
                    hx, hy = math.sin(math.radians(me.heading)), -math.cos(math.radians(me.heading))
                    d = 0.0
                    while d < 160.0:
                        d += 5.0
                        if not self.nav.free(self.nav.cell(me.x + hx * d, me.y + hy * d)):
                            break
                    room = max(0.0, d - 15.0)
                    limit = min(limit, max(12.0, math.sqrt(2.0 * decel * room)))
                # What the track has taught (rplearn): where the stretch ahead
                # - every cell along the heading for the next second and 20 m
                # - has a proven safe speed, the racer may go up to its skill's
                # share of the slowest of them, whatever the map says; where a
                # cell within stopping distance has hit racers more than it has
                # let them by, it slows to a crawl. Training (HUB_LEARN_EXPLORE)
                # lets the explorers past their limits, to find out.
                rsk = self.rp_skill(pod)
                limit *= rsk["base"]
                # Kept within reach of the people: a capped skill ahead of its
                # share of the best person's score eases off until it is not.
                share = rsk.get("share")
                if share and not pod.human:
                    bp = self.best_person()
                    if (bp is not None and now - getattr(self, "race_from", now) > 20.0
                            and getattr(me, "score", 0) > share * bp + 40.0):
                        limit *= 0.7
                lr = getattr(self, "learn", None)
                if lr:
                    hx2, hy2 = math.sin(math.radians(me.heading)), -math.cos(math.radians(me.heading))
                    look = v * 1.0 + 20.0
                    proven, d2, worst = True, 0.0, 1e9
                    while d2 < look:
                        d2 += 5.0
                        ss = lr.safe_speed(rplearn_cell(me.x + hx2 * d2, me.y + hy2 * d2))
                        if ss is None:
                            proven = False
                            break
                        worst = min(worst, ss)
                    if proven and rsk["frac"] > 0 and worst < 1e9:
                        limit = max(limit, worst * rsk["frac"])
                    if rsk["hazards"]:
                        d2 = 0.0
                        while d2 < v * v / 16.0 + 25.0:
                            d2 += 5.0
                            if lr.hazard(rplearn_cell(me.x + hx2 * d2, me.y + hy2 * d2)) >= 2:
                                limit = min(limit, 15.0)
                                break
                    ex = float(os.environ.get("HUB_LEARN_EXPLORE", "0") or 0)
                    if ex > 0 and not pod.human:
                        limit *= 1.0 + ex
                if v > limit + 3:
                    throttle = 0
                elif v > limit:
                    throttle = min(throttle, 0x180)
            if door_wait:
                throttle = 0
            # A way between walls (the route's point is by one): not flat out
            # - a racer that meets a wall at full speed is wrecked.
            if self.nav and getattr(self.nav, "edge", None):
                c = self.nav.cell(wx, wy)
                if 0 <= c[0] < self.nav.w and 0 <= c[1] < self.nav.h and self.nav.edge[c[1] * self.nav.w + c[0]] >= 3:
                    throttle = min(throttle, 0x2A0)
            if now < getattr(pod, "unstick_until", 0):
                a1, a2 = (0, 0x80) if pod.unstick_dir > 0 else (0x80, 0)
                throttle = 0x340
            out = (rio([0xC0, 0xA0, throttle >> 8, throttle & 0xFF]) +
                   rio([0xC0, 0xA1, 0, a1]) + rio([0xC0, 0xA2, 0, a2]))
            out += self.weapons(pod, me, now)
            # Boost, with the chute to stop it (HUB_RP_BOOST=1). A boost cannot
            # be braked by the throttle - some 4 s climbing to ~120 m/s - but
            # the CHUTE (slot 0 on every vehicle, on no trigger; 2 a race,
            # 3 on the Lepton) slows a racer about twice as hard as letting
            # off. So: a boost (its own slot, 4 - A5 also fires the weapon
            # on the armed ones) only with a chute left for it, only on a
            # straight with 850 m clear on the map; the chute when the wall
            # ahead comes nearer than the racer could stop from its speed.
            # Measured, all 16 tracks: 249 a racer against 535 without - one
            # boost each, nearly every one chuted, and still the wrecks of
            # the map's unseen bars. So it is off.
            rsk = self.rp_skill(pod)
            lr = getattr(self, "learn", None)
            explore = float(os.environ.get("HUB_LEARN_EXPLORE", "0") or 0) > 0
            if ((os.environ.get("HUB_RP_BOOST", "0") == "1" or (rsk["boost"] and lr) or (explore and lr))
                    and self.nav and pod.vehicle not in (3, 6, 20, 21) and not pod.human):
                if not hasattr(pod, "chutes"):
                    pod.chutes = 3 if pod.vehicle == 19 else 2
                    pod.boosts_used = 0
                hx, hy = math.sin(math.radians(me.heading)), -math.cos(math.radians(me.heading))
                def clear_ahead(limit):
                    d = 0.0
                    while d < limit:
                        d += 5.0
                        if not self.nav.free(self.nav.cell(me.x + hx * d, me.y + hy * d)):
                            return d
                    return limit
                bt = getattr(pod, "boost_at", 0)
                if getattr(pod, "bdown", 0) and now - pod.bdown > 0.3:
                    out += rio([0xB0, pod.bcode]); pod.bdown = 0
                def proven_ahead(dist, need):
                    keys, d3 = [], 0.0
                    while d3 < dist:
                        d3 += 10.0
                        keys.append(rplearn_cell(me.x + hx * d3, me.y + hy * d3))
                    return lr.boost_proven(keys, need)
                # where to boost: a straight the track has proven (every cell
                # 400 m along clean at boost speed, as often as the skill
                # asks, and never bad) - or, training, the map's 850 m clear,
                # to find out
                if lr and rsk["boost"] and not explore:
                    go = proven_ahead(400.0, rsk["boost"])
                elif explore and lr:
                    go = clear_ahead(850.0) >= 850.0 and not proven_ahead(0.0, 0) is None
                else:
                    go = clear_ahead(850.0) >= 850.0
                if getattr(pod, "bdown", 0) and now - pod.bdown > 0.3:
                    pass
                elif (pod.chutes > pod.boosts_used and now - bt > 12.0 and 25.0 < v < 40.0 and abs(err) < 5
                        and not door_slow and go):
                    pod.bcode = 4 * 4 + 1
                    out += rio([0xB1, pod.bcode]); pod.bdown = now; pod.boost_at = now; pod.boosts_used += 1
                    self.boosts[pod.node] = self.boosts.get(pod.node, 0) + 1
                elif now - bt < 12.0 and v > 35.0 and pod.chutes > 0 and not getattr(pod, "chute_at", 0) > bt:
                    wall = clear_ahead(400.0)
                    if wall < v * v / (2 * 8.0) + 40.0:
                        pod.bcode = 0 * 4 + 1
                        out += rio([0xB1, pod.bcode]); pod.bdown = now; pod.chute_at = now; pod.chutes -= 1
                        self.chutes_used[pod.node] = self.chutes_used.get(pod.node, 0) + 1
            # Trigger 1 (button A5) boosts - a racer goes three times as far
            # with it, and wrecks itself: it costs more in wrecks than it wins, so
            # it is off unless HUB_TRIGGER=A5. (Measured: a boost cannot be
            # braked - some 4 s climbing to ~120 m/s, throttle shut or not,
            # ~400 m, then slowing ~15 m/s each second; A6/A7 do not stop it.
            # It earns 60-90 points; a wall met at that speed costs ~1300. All
            # 16 tracks: no boost 471 a racer, this rule 125, only with 850 m
            # clear on the map and never twice running 325.) When on, only where the way is straight
            # and clear: lined up on the route 150 m and 400 m ahead, at
            # speed, no door near. (HUB_TRIGGER=A6 etc. tries another; =0
            # none.)
            trig = os.environ.get("HUB_TRIGGER", "0")
            if trig and trig != "0":
                btn = int(trig, 16)
                straight = False
                if (self.nav and abs(err) < 6 and v > 25 and not door_slow
                        and now - getattr(pod, "trig_at", 0) > 4.0 and not getattr(pod, "trig_down", 0)):
                    straight = True
                    for m_ahead in (150.0, 400.0):
                        w = self.nav.waypoint(me.x, me.y, (zx, zy), max(2, int(m_ahead / getattr(self.nav, "cell_m", 10.0))))
                        if not w or math.hypot(w[0] - me.x, w[1] - me.y) < m_ahead * 0.85:
                            straight = False; break
                        h = math.degrees(math.atan2(w[0] - me.x, -(w[1] - me.y))) % 360.0
                        if abs((h - me.heading + 540.0) % 360.0 - 180.0) > 4.0:
                            straight = False; break
                if getattr(pod, "trig_down", 0) and now - pod.trig_down > 0.3:
                    out += rio([0xB0, btn]); pod.trig_down = 0
                elif straight:
                    out += rio([0xB1, btn]); pod.trig_down = pod.trig_at = now
                    if self.args.debug:
                        print("  boost: pod %d at %.0f,%.0f v %.1f" % (pod.node, me.x, me.y, v), flush=True)
            self.send(pod, b"R", out)
            if os.environ.get("HUB_STEERLOG"):
                print("  s%d %.2f h %.1f v %.1f err %.0f rate %.0f a1 %d a2 %d thr %X"
                      % (pod.node, now - self.t0, me.heading, me.speed * 360, err, rate, a1, a2, throttle), flush=True)
            if self.args.debug and int(now * 10) % 20 == 0:
                print("  racer %d: at %.0f,%.0f h %.0f v %.1f -> zone %d (%.0f,%.0f) wp %.0f,%.0f err %.0f"
                      % (pod.node, me.x, me.y, me.heading, me.speed * 360, pod.zone, zx, zy, wx, wy, err), flush=True)
            return
        down = {p.node for p in self.pods if p.down}
        foes = [m for t, m in self.mechs.items()
                if t != pod.node and t not in down and now - m.seen < 3.0]
        if not foes:
            self.send(pod, b"R", rio([0xC0, 0xA0, 0, 0]))
            return
        # A person's Mech counts as half as far: the CPU pilots come for
        # the people first, as a centre's would have been set to.
        humans = {p.node for p in self.pods if p.human}
        # (HUB_BOT=0: the first CPU pilot - nearest foe, turn by the error,
        # fire inside 6 degrees. Else the better one below.)
        smart = os.environ.get("HUB_BOT", "1") != "0"
        hold_fire = False
        taken = lambda m: sum(n for (_, t), n in self.hits.items() if t == m.thing)
        if smart:
            # One target until it is down, gone three seconds, or far out of
            # reach: switching every tenth of a second spread the hits over
            # every Mech and killed none. A new one is the nearest, a person
            # counting half as far, one already hurt worth more.
            cur = self.mechs.get(getattr(pod, "target", None)) if os.environ.get("HUB_BOT_LOCK", "1") != "0" else None
            if (cur is None or cur.thing in down or cur.thing == pod.node or now - cur.seen > 3.0
                    or math.hypot(cur.x - me.x, cur.y - me.y) > self.args.fire_range * 1.5):
                cur = min(foes, key=lambda m: math.hypot(m.x - me.x, m.y - me.y)
                          * (0.5 if m.thing in humans else 1.0) * (1.0 - min(0.5, taken(m) / 150.0)))
                pod.target = cur.thing
                pod.acquired = now              # (a new target: the reaction time starts)
            foe = cur
        else:
            foe = min(foes, key=lambda m: math.hypot(m.x - me.x, m.y - me.y) * (0.5 if m.thing in humans else 1.0))
        dx, dy = foe.x - me.x, foe.y - me.y
        dist = math.hypot(dx, dy)
        sk = self.skill()
        if smart and sk["lead"] and os.environ.get("HUB_BOT_LEAD", "1") != "0":
            # Where the foe will be, not where it was: its position here is a
            # tenth of a second old and more by the time the pod turns and
            # fires, and a shell flies some 800 m a second.
            lead = 0.15 + dist / 800.0
            dx += getattr(foe, "vx", 0.0) * lead
            dy += getattr(foe, "vy", 0.0) * lead
        # Heading h walks along (sin h, -cos h): 0 is -Y, 90 is +X.
        want = math.degrees(math.atan2(dx, -dy)) % 360.0
        err = (want - me.heading + 540.0) % 360.0 - 180.0
        if smart:
            # Steered on the error less the turn already under way, so the
            # Mech settles on its foe instead of swinging past it - the
            # racers' rule (u = 1.4 err - 0.5 rate), in this stick's units.
            last = getattr(pod, "aim_last", None)
            rate = 0.0
            if last and now > last[0]:
                rate = ((me.heading - last[1] + 540.0) % 360.0 - 180.0) / (now - last[0])
            pod.aim_last = (now, me.heading)
            pod.turn_rate = rate
            u = 6.0 * err - 1.5 * rate
            turn = min(0x80, int(abs(u)))
            a1, a2 = (0, turn) if u > 0 else (turn, 0)
            # Every weapon in reach - small lasers and machine guns 150 m,
            # medium lasers 350 (vehicles.py --weapons): closing to 70 m,
            # firing as it goes. (HUB_BOT_STAND=M: stop at M metres and
            # stand - 140 m measured no better.)
            stand = float(os.environ.get("HUB_BOT_STAND", "0"))
            if stand > 0:
                throttle = 0x340 if dist > stand + 110 else (0x1A0 if dist > stand else 0)
            else:
                throttle = 0x340 if dist > 250 else (0x1A0 if dist > 120 else (0xD0 if dist > 70 else 0))
            # Strafing: a Mech that stands to trade fire is easy to hit, one
            # that keeps moving is not. The legs circle the foe at a fighting
            # range, turning the other way every 6 to 14 s and when hit hard,
            # and the torso - analog A4 turns it all the way round, some 22
            # degrees a second for 0x40 - keeps the crosshair on the foe.
            # (HUB_BOT_STRAFE=0 off; HUB_BOT_STRAFE_NODES=1,3 for some pods.)
            nodes = os.environ.get("HUB_BOT_STRAFE_NODES", "")
            strafe = (sk["strafe"] and os.environ.get("HUB_BOT_STRAFE", "1") != "0" and hasattr(pod, "twist")
                      and (not nodes or str(pod.node) in nodes.split(",")) and dist < 400)
            if strafe:
                if now >= getattr(pod, "orbit_flip", 0) or len([t for t in self.hit_times.get(pod.node, [])
                                                                if now - t < 2.0]) >= 3:
                    pod.orbit_dir = -getattr(pod, "orbit_dir", 1) if getattr(pod, "orbit_flip", 0) else (1 if pod.node % 2 else -1)
                    pod.orbit_flip = now + 6.0 + (hash((pod.node, int(now))) % 9)
                rng = float(os.environ.get("HUB_BOT_RANGE", "110"))
                if os.environ.get("HUB_BOT_RANGE_MIX"):
                    # (training: a new distance, 60-220 m, each time the circle
                    # turns back - every 'Mech tried at every range)
                    if getattr(pod, "mix_flip", None) != getattr(pod, "orbit_flip", 0):
                        pod.mix_flip = getattr(pod, "orbit_flip", 0)
                        pod.mix_rng = random.uniform(60.0, 220.0)
                    rng = getattr(pod, "mix_rng", rng)
                # (learned: the distance this 'Mech's weapons have done best
                # at on this map - btlearn - for the skills that use it)
                if self.btlearn and sk.get("learn") and not os.environ.get("HUB_BOT_RANGE") and not os.environ.get("HUB_BOT_RANGE_MIX"):
                    br = self.btlearn.best_range(pod.vehicle)
                    if br:
                        rng = max(50.0, min(250.0, br))
                # (and a veteran keeps out of where 'Mechs keep dying: its
                # circle turns back before a cell 30 m along its way that has)
                if self.btlearn and sk.get("avoid") and now - getattr(pod, "avoid_at", 0) > 3.0:
                    hl = math.radians(me.heading)
                    ax, ay = me.x + math.sin(hl) * 30.0, me.y - math.cos(hl) * 30.0
                    if self.btlearn.danger(btlearn_cell(ax, ay)) >= 2:
                        pod.orbit_dir = -getattr(pod, "orbit_dir", 1)
                        pod.avoid_at = now
                # tangent, bent inward when too far and outward when too near
                bend = max(-50.0, min(50.0, (dist - rng) * 0.6))
                legs = (want + pod.orbit_dir * (90.0 - bend)) % 360.0
                lerr = (legs - me.heading + 540.0) % 360.0 - 180.0
                lu = 6.0 * lerr - 1.5 * rate
                turn = min(0x80, int(abs(lu)))
                a1, a2 = (0, turn) if lu > 0 else (turn, 0)
                throttle = 0x280 if abs(lerr) < 60 else 0x140
                # Stop and fire: a Mech's shots fired on the move almost all
                # miss (1 in 100 against 1 in 8 standing), so it circles for a
                # couple of seconds, plants - legs still, the torso on the foe
                # - for a volley, and moves again. (HUB_BOT_POP=move,plant s)
                mv, pl = (float(x) for x in os.environ.get("HUB_BOT_POP", "1.0,2.0").split(","))
                phase = (now - getattr(pod, "pop_from", 0.0)) % (mv + pl)
                if not getattr(pod, "pop_from", 0.0):
                    pod.pop_from = now
                pod.planted = phase >= mv
                if pod.planted:
                    # planted, the legs turn to face the foe: the shots follow
                    # the legs, not the torso's twist (twisted, 3 hits in a
                    # match; facing, 21)
                    throttle = 0
                    u2 = 6.0 * ((want - me.heading + 540.0) % 360.0 - 180.0) - 1.5 * rate
                    t2 = min(0x80, int(abs(u2)))
                    a1, a2 = (0, t2) if u2 > 0 else (t2, 0)
                pod.twist_aim = os.environ.get("HUB_BOT_TWISTAIM", "1") == "1"
                if pod.twist_aim:
                    # No planting: the torso twisted onto the foe as the legs
                    # circle - the crosshair, which turns with it, is what
                    # aims now that the picks are answered - and the trigger
                    # pressed while the pod reports the foe under it. One
                    # such bot against two that stand: it dealt 141 and took
                    # 9, where planting dealt 61-72 and took 102-161
                    # (HUB_BOT_TWISTAIM=0: plant to fire, legs aiming).
                    pod.planted = False
                    throttle = 0x280 if abs(lerr) < 60 else 0x140
                    u2 = 6.0 * lerr - 1.5 * rate
                    t2 = min(0x80, int(abs(u2)))
                    a1, a2 = (0, t2) if u2 > 0 else (t2, 0)
                    tsign = float(os.environ.get("HUB_BOT_TWISTSIGN", "1"))
                    torso = (me.heading + tsign * pod.twist) % 360.0
                    terr = (want - torso + 540.0) % 360.0 - 180.0
                    # ahead of the error: against the legs' own turn, with the
                    # foe's bearing as it moves round (A4 0x40 is some 22
                    # degrees a second, A4 > 0 turning the twist down)
                    lastw = getattr(pod, "want_last", None)
                    wrate = 0.0
                    if lastw and 0.02 < now - lastw[0] < 1.0:
                        wrate = ((want - lastw[1] + 540.0) % 360.0 - 180.0) / (now - lastw[0])
                    pod.want_last = (now, want)
                    ff = (rate - wrate) * (0x40 / 22.0) / tsign if os.environ.get("HUB_BOT_TWISTFF", "1") != "0" else 0.0
                    pod.twist_cmd = max(-0xC0, min(0xC0, int(ff - tsign * terr * 5)))
                    err = terr
                else:
                    # The torso stays centred (A4 > 0 turns the twist down):
                    # the legs aim.
                    tw_err = (pod.twist + 540.0) % 360.0 - 180.0
                    pod.twist_cmd = max(-0x60, min(0x60, int(tw_err * 4)))
                    err = (want - me.heading + 540.0) % 360.0 - 180.0
            else:
                pod.twist_cmd = None
            # Pressed too hard - already badly hurt (30 hits since it dropped
            # in) and hit six times in the last six seconds, or three with two
            # foes within 300 m facing it - it breaks off: away from them at
            # full speed for four seconds, weaving, no firing, and not again
            # for twenty. (Breaking off at the first pressure, it spent the
            # fight running: 12 hits a minute against 27.)
            ts = [t for t in self.hit_times.get(pod.node, []) if now - t < 6.0]
            hurt = sum(1 for t in self.hit_times.get(pod.node, []) if t > pod.started)
            facing = [m for m in foes if math.hypot(m.x - me.x, m.y - me.y) < 300.0
                      and abs((math.degrees(math.atan2(me.x - m.x, -(me.y - m.y))) - m.heading + 540.0) % 360.0 - 180.0) < 20.0]
            if (os.environ.get("HUB_BOT_RETREAT", "1") != "0"
                    and getattr(pod, "retreat_until", 0) <= now and now > getattr(pod, "retreat_ok", 0)
                    and hurt >= 30 and (len(ts) >= 6 or (len(facing) >= 2 and len(ts) >= 3))):
                pod.retreat_until, pod.retreat_ok = now + 4.0, now + 24.0
                if self.args.debug:
                    print("  pilot %d breaks off: %d hits in 6 s, %d facing" % (pod.node, len(ts), len(facing)), flush=True)
            if getattr(pod, "retreat_until", 0) > now:
                cx = sum(m.x for m in foes) / len(foes); cy = sum(m.y for m in foes) / len(foes)
                away = (math.degrees(math.atan2(me.x - cx, -(me.y - cy))) + 30.0 * math.sin(now * 1.5)) % 360.0
                err2 = (away - me.heading + 540.0) % 360.0 - 180.0
                turn = min(0x80, int(abs(err2) * 6))
                a1, a2 = (0, turn) if err2 > 0 else (turn, 0)
                throttle = 0x340 if abs(err2) < 60 else 0x100
                hold_fire = True                # (no firing while it runs)
        else:
            turn = min(0x80, int(abs(err) * 6))
            a1, a2 = (0, turn) if err > 0 else (turn, 0)     # A2 turns up, A1 down
            throttle = 0x340 if dist > 200 else (0x1A0 if dist > 90 else 0)
        if abs(err) > 60 and not hold_fire and getattr(pod, "twist_cmd", None) is None:
            throttle = min(throttle, 0x100)
        # Firing six seconds and the foe not hit - a building between them, a
        # ridge - it walks round for a few: two bots stood 74 m apart for a
        # whole match shooting the building in their way. (Hits are the 0xEA
        # damage reports, from any pod, naming the foe.)
        hit = sum(n for (_, t), n in self.hits.items() if t == foe.thing)
        if getattr(pod, "retreat_until", 0) > now:
            pass
        elif getattr(pod, "around_until", 0) > now:
            want2 = (want + 80.0 * pod.around_dir) % 360.0
            err2 = (want2 - me.heading + 540.0) % 360.0 - 180.0
            turn = min(0x80, int(abs(err2) * 6))
            a1, a2 = (0, turn) if err2 > 0 else (turn, 0)
            throttle = 0x340 if abs(err2) < 60 else 0x100
            err = 180.0                         # (no firing while it goes round)
        elif pod.firing and getattr(pod, "aim_foe", None) == foe.thing:
            if hit > pod.aim_hits:
                pod.aim_at, pod.aim_hits = now, hit
            elif now - pod.aim_at > 6.0:
                pod.around_until = now + 4.0 + (pod.node % 3)
                pod.around_dir = 1 if (int(now) + pod.node) % 2 else -1
                pod.aim_foe = None
        else:
            pod.aim_foe, pod.aim_at, pod.aim_hits = foe.thing, now, hit
        out = (rio([0xC0, 0xA0, throttle >> 8, throttle & 0xFF]) +
               rio([0xC0, 0xA1, 0, a1]) + rio([0xC0, 0xA2, 0, a2]))
        tw = getattr(pod, "twist_cmd", None)
        if tw is not None or getattr(pod, "twisting", False):
            tw = tw or 0
            out += rio([0xC0, 0xA4, (tw >> 8) & 0xFF, tw & 0xFF])
            pod.twisting = tw != 0
        sign = float(os.environ.get("HUB_BOT_PITCH", "-1") or 0) if sk["pitch"] else 0.0
        if smart and sign and hasattr(pod, "pitch"):
            # The torso tipped to the foe's height (analog A3 moves the tip,
            # +0x100, at a rate; the pod reports it): on open ground the torso
            # stands level, on the maps' slopes a level torso shoots over or
            # under. Measured from the drop points: 9.4 hits a minute untipped,
            # 10.6 and 13.1 tipped (HUB_BOT_PITCH=-1, the way that helps), 8.3
            # tipped the other way.
            # (and up to its torso. Tuned first against a pick shape that went
            # 3 m into the ground - +10 then - and again against the Mech's
            # real extent (battlepod.c pick_answer): level, the hits were on
            # the feet and lower legs; +4 arms, hips and thighs; +6 arms,
            # hips and the torso; +8 more torso but fewer hits. +6, for
            # centre mass. HUB_BOT_AIMUP)
            up = float(os.environ.get("HUB_BOT_AIMUP", "6") or 0)
            want_p = math.degrees(math.atan2(foe.z - me.z + up, max(dist, 1.0))) * sign
            rate_p = max(-0x40, min(0x40, int((want_p - pod.pitch) * 8)))
            out += rio([0xC0, 0xA3, (rate_p >> 8) & 0xFF, rate_p & 0xFF])
        # The trigger is held while the target is in front, as a pilot would
        # hold it; the weapons recycle at their own rate.
        # (smart: inside a Mech's half width, 5 m, of the line of fire - 6
        # degrees is 30 m wide at 300 m - but never under a degree)
        tol = max(1.0, math.degrees(math.atan2(5.0, max(dist, 1.0)))) * sk["tol"] if smart else 6.0
        if getattr(pod, "twist_cmd", None) is not None:
            tol = max(2.0, math.degrees(math.atan2(6.0, max(dist, 1.0)))) * sk["tol"]   # (strafing: a little looser)
        aimed = abs(err) < tol and dist < self.args.fire_range and not hold_fire
        # The game's own crosshair: the pod says what is under it (the
        # emulator answers the pick queries, battlepod.c pick_answer). On the
        # target, fire whatever the estimate says; on nothing, or a friend,
        # hold. Measured, it fires less and deals less (3-minute arena: 175
        # damage on the estimate alone, 148 with the crosshair too, 128 on the
        # crosshair only), so it is off: HUB_BOT_XHAIR=1 or 2 to try.
        if smart and os.environ.get("HUB_BOT_XHAIR", "0") != "0" and time.time() - getattr(pod, "xhair_at", 0) < 1.0:
            on = getattr(pod, "xhair", 0)
            if on == foe.thing and dist < self.args.fire_range and not hold_fire:
                aimed = True
            elif os.environ.get("HUB_BOT_XHAIR", "1") == "2":
                aimed = False       # (2: only ever on the crosshair)
        if smart and now - getattr(pod, "acquired", 0.0) < sk["react"]:
            aimed = False       # (still reacting to a new target)
        if (smart and abs(getattr(pod, "turn_rate", 0.0)) > 8.0 and not getattr(pod, "twist_aim", False)
                and (getattr(pod, "twist_cmd", None) is None or os.environ.get("HUB_BOT_STRAFE_GATE", "1") == "1")):
            aimed = False       # still swinging: every such press missed (HUB_AIMSTATS)
        if getattr(pod, "twist_cmd", None) is not None and getattr(pod, "twist_aim", False):
            # twist-aiming on the move: fire on the crosshair alone
            aimed = (time.time() - getattr(pod, "xhair_at", 0) < 1.0 and getattr(pod, "xhair", 0) == foe.thing
                     and dist < self.args.fire_range and not hold_fire)
            pod.xstats = getattr(pod, "xstats", [0, 0])
            pod.xstats[0] += 1
            pod.xstats[1] += getattr(pod, "xhair", 0) == foe.thing
        elif getattr(pod, "twist_cmd", None) is not None and not getattr(pod, "planted", False):
            aimed = False       # strafing: fire only when planted
        if aimed and self.args.heat and smart and now - getattr(pod, "heat_at", 0) < 3.0:
            # Heat on, and the pod saying how hot its Mech is: hold fire from
            # 9 until it is down to 4 - shutdowns start at 12, the ammunition
            # cooks off from 16 (the heat scale, 0x02179760). (HUB_BOT_HEAT=
            # stop,resume)
            hot, cool = (int(x) for x in os.environ.get("HUB_BOT_HEAT", "4,1").split(","))
            if pod.heat >= hot:
                pod.cooling = True
            elif pod.heat <= cool:
                pod.cooling = False
            if getattr(pod, "cooling", False):
                aimed = False
        elif aimed and self.args.heat and smart:
            # (no word of its heat - an older pod: bursts instead)
            burst, cool = (float(x) for x in os.environ.get("HUB_BOT_BURST", "3,6").split(","))
            if not getattr(pod, "burst_from", 0):
                pod.burst_from = now
            if now - pod.burst_from > burst:
                if now - pod.burst_from < burst + cool:
                    aimed = False
                else:
                    pod.burst_from = now
        if self.args.debug and int(now * 10) % 20 == 0:
            print("  pilot %d: me %.0f,%.0f h %.0f  foe %.0f,%.0f  want %.0f err %.0f dist %.0f%s"
                  % (pod.node, me.x, me.y, me.heading, foe.x, foe.y, want, err, dist,
                     "  FIRE" if aimed else ""), flush=True)
        # All three trigger groups (buttons A5, A6, A7).
        # Pressed again every so often: a press that lands while the Mech is
        # still dropping in is ignored, and a pilot who thinks he is holding
        # the trigger would never press it again.
        if aimed and (not pod.firing or now >= pod.fire_at):
            if pod.firing:
                out += rio([0xB0, 0xA5]) + rio([0xB0, 0xA6]) + rio([0xB0, 0xA7])
            out += rio([0xB1, 0xA5]) + rio([0xB1, 0xA6]) + rio([0xB1, 0xA7])
            # (each press, by what made it hard: the foe moving, this Mech
            # still turning - for HUB_AIMSTATS)
            kind = ("moving" if foe.speed * 360.0 > 8.0 else "still") + "/" + (
                "turning" if abs(getattr(pod, "turn_rate", 0.0)) > 8.0 else "steady")
            pod.press_kind = kind
            self.aimstats[kind] = self.aimstats.get(kind, [0, 0])
            self.aimstats[kind][0] += 1
            pod.firing, pod.fire_at = True, now + sk["cadence"]
        elif not aimed and pod.firing:
            out += rio([0xB0, 0xA5]) + rio([0xB0, 0xA6]) + rio([0xB0, 0xA7])
            pod.firing = False
        self.send(pod, b"R", out)

    # -- the operator's view, as text for now ------------------------------

    def status(self, now):
        rows = []
        for pod in self.pods:
            m = self.mechs.get(pod.node)
            live = m and now - m.seen < 3.0
            rows.append("%s%d %s %7.0f %7.0f %5.0f %5.1f" % (
                "you" if pod.human else "bot", pod.node,
                "live" if live else ("wait" if not pod.addr else "----"),
                m.x if m else 0, m.y if m else 0, m.heading if m else 0,
                (m.speed * 360.0) if m else 0))
        if os.environ.get("HUB_OBJTYPE") == "12":
            rows = [r + " s%.0f" % getattr(self.mechs.get(p.node), "score", 0) for r, p in zip(rows, self.pods)]
        if self.args.heat:
            rows = [r + " h%d%s" % (getattr(p, "heat", 0), "!" if getattr(p, "heat_pending", False) else "")
                    for r, p in zip(rows, self.pods)]
        print("t %5.0f  relayed %6d | %s" % (now - self.t0, self.relayed, " | ".join(rows)),
              flush=True)

    def race_end(self, now):
        """A race's end, as the console made it: the game time the welcome
        gave (+0x3C, hundredths) run out on the pods' clocks, the Director
        is sent its exit script (HUB_EXIT_MISSION, rp1Exit) - the winner's
        camera and the leader's name - and the race is over."""
        exit_name = os.environ.get("HUB_EXIT_MISSION")
        thing = os.environ.get("HUB_MISSION_THING")
        if not exit_name or not thing or getattr(self, "ended_at", 0):
            return
        if not getattr(self, "race_from", 0):
            return
        length = int(os.environ.get("HUB_GAME_HUNDREDTHS", "600000")) / 100.0
        if now - self.race_from < length:
            return
        self.ended_at = now
        for pod in self.pods:
            if pod.addr:
                self.send(pod, b"P", addressed(pkt(0xED, 0x40, [
                    (0x0A, "16s", exit_name.encode()), (0x32, ">l", int(thing))]), pod.node))
        order = self.standings()
        # The result as it stood at the finish - what happens on the pods
        # after (their exit, a racer gone quiet) does not change it.
        self.final = {pod.node: (k + 1, getattr(m, "zones_passed", 0) if m else 0,
                                 round(getattr(m, "dist", 0.0), 1) if m else 0,
                                 round(getattr(m, "score", 0.0)) if m else 0) for k, (pod, m) in enumerate(order)}
        print("hub: the race is over at %.0f s: %s" % (now - self.t0, exit_name), flush=True)
        print("hub: weapon uses %s; boosts %s; chutes %s; wrecks %s; wrecks caused %s" % (
            self.wshots, self.boosts, self.chutes_used, {q.node: getattr(q, "wrecks", 0) for q in self.pods},
            {q.node: getattr(q, "wrecked", 0) for q in self.pods}), flush=True)
        if getattr(self, "learn", None) and not os.environ.get("HUB_LEARN_FREEZE"):
            try:
                self.learn.save()
                print("hub: learning saved: %d races, %d cells" % (self.learn.races, len(self.learn.cells)), flush=True)
            except OSError as e:
                print("hub: learning not saved: %s" % e, flush=True)
        # The result in the cockpits ('W'): the console showed it on its own
        # screen, and the pods' view goes empty under the exit script.
        lines = ["RACE OVER - %s WINS" % (order[0][0].name or "POD %d" % order[0][0].node).upper()]
        for k, (pod, m) in enumerate(order):
            z = getattr(m, "zones_passed", 0) if m else 0
            lines.append("%d. %-8s %5.0f PTS %d ZONE%s %5.0f M" % (k + 1, (pod.name or "POD %d" % pod.node).upper()[:8],
                         getattr(m, "score", 0.0) if m else 0, z, "" if z == 1 else "S",
                         getattr(m, "dist", 0.0) if m else 0))
        for pod in self.pods:
            if pod.addr and pod.human:
                self.send(pod, b"W", "\n".join(lines).encode("ascii", "replace"))
        for k, (pod, m) in enumerate(order):
            print("hub: %d. %s - %d zones, %.0f m, score %.0f" % (k + 1, pod.name or "Pod %d" % pod.node,
                  getattr(m, "zones_passed", 0) if m else 0, getattr(m, "dist", 0.0) if m else 0,
                  getattr(m, "score", 0.0) if m else 0), flush=True)

    def finish(self, now, why):
        """The race over as it stands: places frozen, written for the
        launcher and the careers."""
        self.ended_at = now
        order = self.standings()
        self.final = {pod.node: (k + 1, getattr(m, "zones_passed", 0) if m else 0,
                                 round(getattr(m, "dist", 0.0), 1) if m else 0,
                                 round(getattr(m, "score", 0.0)) if m else 0) for k, (pod, m) in enumerate(order)}
        print("hub: the race is over at %.0f s: %s" % (now - self.t0, why), flush=True)
        print("hub: weapon uses %s; boosts %s; chutes %s; wrecks %s; wrecks caused %s" % (
            self.wshots, self.boosts, self.chutes_used, {q.node: getattr(q, "wrecks", 0) for q in self.pods},
            {q.node: getattr(q, "wrecked", 0) for q in self.pods}), flush=True)
        if getattr(self, "learn", None) and not os.environ.get("HUB_LEARN_FREEZE"):
            try:
                self.learn.save()
                print("hub: learning saved: %d races, %d cells" % (self.learn.races, len(self.learn.cells)), flush=True)
            except OSError as e:
                print("hub: learning not saved: %s" % e, flush=True)
        for k, (pod, m) in enumerate(order):
            print("hub: %d. %s - %d zones, %.0f m, score %.0f" % (k + 1, pod.name or "Pod %d" % pod.node,
                  getattr(m, "zones_passed", 0) if m else 0, getattr(m, "dist", 0.0) if m else 0,
                  getattr(m, "score", 0.0) if m else 0), flush=True)

    # The CPU pilots' skill (--bot-skill): 1 a rookie - sloppy aim, slow to
    # react, slow on the trigger, standing to trade fire; 2 a regular -
    # strafes, leads, tips the torso, a little looser and slower than
    # 3, a veteran - everything at its sharpest (the pilots as they were
    # before there were levels).
    # learn: fight at the range this map has shown its 'Mech does best at
    # (btlearn); avoid: keep out of where 'Mechs keep dying.
    SKILLS = {1: {"tol": 3.0, "react": 1.2, "cadence": 2.5, "lead": False, "pitch": False, "strafe": False},
              2: {"tol": 1.6, "react": 0.6, "cadence": 1.8, "lead": True, "pitch": True, "strafe": True,
                  "learn": True},
              3: {"tol": 1.0, "react": 0.25, "cadence": 1.5, "lead": True, "pitch": True, "strafe": True,
                  "learn": True, "avoid": True}}

    def skill(self):
        return self.SKILLS.get(int(getattr(self.args, "bot_skill", 3) or 3), self.SKILLS[3])

    def credited(self):
        """Kills as scored: a Mech destroyed may be told by more than one
        pod - once per Mech within a few seconds. Only Mechs count, a
        building can fall too."""
        nodes = {p.node for p in self.pods}
        credited, last = [], {}
        for t, thing, shooter in self.kills:
            if shooter in nodes and thing in nodes and shooter != thing and t - last.get(thing, -99) > 5:
                credited.append((t, thing, shooter))
                last[thing] = t
        return credited

    def match_end(self, now):
        """A timed 3.0 match's end: the time run out, the result over the
        cockpits' view ('W', as a race's) for the 12 s before the centre
        closes - kills first, then fewest deaths, then least damage taken."""
        if getattr(self, "ended_at", 0):
            return
        self.ended_at = now
        credited = self.credited()
        rows = []
        for pod in self.pods:
            k = sum(1 for _, thing, shooter in credited if shooter == pod.node)
            d = sum(1 for _, thing, shooter in self.kills if thing == pod.node and shooter == 0)
            rows.append((pod, k, d, self.hits.get((pod.node, pod.node), 0)))
        rows.sort(key=lambda r: (-r[1], r[2], r[3]))
        name = lambda pod: (pod.name or "POD %d" % pod.node).upper()[:8]
        tie = len(rows) > 1 and rows[0][1:3] == rows[1][1:3]
        lines = ["MATCH OVER - " + ("A DRAW" if tie or not rows else "%s WINS" % name(rows[0][0]))]
        for n, (pod, k, d, _) in enumerate(rows):
            lines.append("%d. %-8s %2d KILL%s %2d DEATH%s" % (n + 1, name(pod), k, " " if k == 1 else "S",
                                                         d, "" if d == 1 else "S"))
        for pod in self.pods:
            if pod.addr and pod.human:
                self.send(pod, b"W", "\n".join(lines).encode("ascii", "replace"))
        print("hub: the match is over at %.0f s" % (now - self.t0), flush=True)
        if self.btlearn and not os.environ.get("HUB_LEARN_FREEZE"):
            try:
                self.btlearn.save()
                print("hub: learning saved: %d matches" % self.btlearn.matches, flush=True)
            except OSError as e:
                print("hub: learning not saved: %s" % e, flush=True)
        for line in lines[1:]:
            print("hub: " + line, flush=True)

    def standings(self):
        """The racers in order, as the game places them: its own score (D6
        +0x38: 1000 to begin, 500 less for a wreck, 500 more for a kill, a
        little for going) - the place its HUD shows ("2ND") follows it - then
        zones passed, then distance covered."""
        rows = [(p, self.mechs.get(p.node)) for p in self.pods]
        return sorted(rows, key=lambda r: (-round(getattr(r[1], "score", 0.0) if r[1] else 0.0),
                                           -(getattr(r[1], "zones_passed", 0) if r[1] else 0),
                                           -(getattr(r[1], "dist", 0.0) if r[1] else 0)))

    def link_name(self, pod):
        """The name a PLAYER_LINK carries at +0x0A. A racer's pod prints it on
        its status line, so Red Planet's is the pilot's; 3.0's stays as it
        was (the script's name, which its HUD does not show)."""
        if os.environ.get("HUB_OBJTYPE") == "12" and pod.name:
            return pod.name.upper().encode("ascii", "replace")[:15]
        return os.environ.get("HUB_MISSION", "B1_BattleTech_1").encode()

    def vehicle_pkt(self, pod, x, y, facing):
        """Its MECH_CLASS: an 0xE4 of its class at a place, facing a way.
        The Mech belongs to its pod: +0x08 is the owner word, and a hit on a
        Mech another pod owns is sent to that pod as 0xBA."""
        return addressed(pkt(0xE4, 0x60, [
            (0x0E, ">l", int(os.environ.get("HUB_OBJTYPE", "1"))), (0x12, ">l", pod.node),
            (0x16, ">f", x), (0x1A, ">f", y), (0x1E, ">f", pod.drop_z),
            (0x22, "8s", pod.name.encode("ascii", "replace")[:8]),
            (0x4A, ">h", pod.vehicle), (0x4E, ">h", pod.paint),
            (0x50, ">f", facing)]), pod.node)

    def learn_block(self, me):
        """A CPU racer stuck where the map says it can go: something there
        the map does not know (a thing hung in an arch, a lip). The place
        12 m ahead of it is made wall and every route planned again, in the
        background - so no racer is sent into it again. Not near a start
        line or a door; forty at most a race."""
        if not self.nav or os.environ.get("HUB_NOLEARN") or len(self.learned) >= 40:
            return
        h = math.radians(me.heading)
        x, y = me.x + math.sin(h) * 12.0, me.y - math.cos(h) * 12.0
        if any(math.hypot(x - d[1], y - d[2]) < 60.0 for d in (getattr(q, "drop", None) for q in self.pods) if d):
            return
        if any(math.hypot(x - d[0], y - d[1]) < 60.0 for d in self.doors):
            return
        c = self.nav.cell(x, y)
        if c in self.learned:
            return
        self.learned.add(c)
        self.nav.block(x, y)
        print("hub: learned a block at %.0f,%.0f (%d)" % (x, y, len(self.learned)), flush=True)
        if not getattr(self, "replanning", False):
            import threading
            def again():
                try:
                    self.nav.replan()
                finally:
                    self.replanning = False
            self.replanning = True
            threading.Thread(target=again, daemon=True).start()

    def welcome_for(self, pod, restart):
        """This pod's welcome, its restart point (heading, x, y, z) at
        +0x4C..+0x58 - where the revive (0x0214F6B2) puts its racer."""
        b = bytearray(self.world[0])
        struct.pack_into(">ffff", b, 0x4C, *restart)
        return addressed(bytes(b), pod.node)

    def restart_follow(self, pod, now):
        """HUB_RESTART_FOLLOW: every few seconds a racer's restart point moves
        to where it was going well a few seconds before (back_on_track) - a
        wreck puts it back there, not on the start line. Only the welcome
        sets the point (0x0210E1F4; nothing else writes 0x02193C2C), so the
        welcome goes again."""
        # (People's racers: "all" for the CPU's too - which then wreck at
        # the same place again and again.)
        # (Red Planet's default: people's; "0" none.)
        mode = os.environ.get("HUB_RESTART_FOLLOW", ("all" if self.course else "1") if os.environ.get("HUB_OBJTYPE") == "12" else "")
        if mode == "0":
            mode = ""
        if not mode or not pod.addr or not getattr(pod, "drop", None) or (not pod.human and mode != "all"):
            return
        if now - getattr(pod, "restart_at", 0) < 4.0:
            return
        pod.restart_at = now
        dr = getattr(pod, "driver", None)
        if dr and dr.line:
            # (a CPU racer: on its line, some way back, on open ground)
            l = dr.line
            for i in range(min(dr.i, len(l.p) - 3) - 4, max(0, dr.i - 30), -1):
                if min(l.room[i - 1:i + 3]) >= 12.0 and max(l.floor[i:i + 8]) - l.floor[i] < 3.0 and l.fly[i] is None:
                    import rpdrive
                    h = rpdrive.bearing(l.p[i + 2][0] - l.p[i][0], l.p[i + 2][1] - l.p[i][1])
                    self.send(pod, b"P", self.welcome_for(pod, (h, l.p[i][0], l.p[i][1], l.floor[i] + 5.4)))
                    break
            return
        spot = self.back_on_track(pod)
        if spot:
            x, y, h = spot
            self.send(pod, b"P", self.welcome_for(pod, (h, x, y, pod.drop_z)))

    def back_on_track(self, pod):
        """Where a racer out of the race comes back: where it was going well
        a few seconds before, facing on down its route - as a racer put back
        after a crash, not sent home. None: the start line."""
        trail = getattr(pod, "trail", [])
        if not self.zones or not self.nav or len(trail) < 2:
            return None
        # (A few seconds back, and in the clear - every cell round it track,
        # none by a wall: a racer built over a block hangs its pod.)
        for x, y in reversed(trail[:-2]):
            c = self.nav.cell(x, y)
            n = self.nav
            if any(not (0 <= c[0] + dx < n.w and 0 <= c[1] + dy < n.h)
                   or n.grid[(c[1] + dy) * n.w + c[0] + dx] != 0
                   for dx in (-1, 0, 1) for dy in (-1, 0, 1)):
                continue
            x, y = n.centre(c)
            goal = self.zones[pod.zone % len(self.zones)]
            w = self.nav.waypoint(x, y, goal, self.ahead)
            if not w:
                continue
            return x, y, math.degrees(math.atan2(w[0] - x, -(w[1] - y))) % 360.0
        return None

    def spectate(self, now):
        """A person whose 'Mech is down watches one still fighting, until
        theirs drops in again or the match ends: the pod watched is asked
        for its view ('S', for the next second; it sends 'V' ten times a
        second) and the hub passes it on, with a caption ('C') of whom they
        are watching and when they drop in. 3.0 only: a racer is back in
        a second. HUB_SPECTATE=0 turns it off; =all watches for the CPU
        pilots' pods too (a test: their pods draw nothing)."""
        mode = os.environ.get("HUB_SPECTATE", "1")
        if mode == "0" or os.environ.get("HUB_OBJTYPE") == "12":
            return
        if now - getattr(self, "spec_tick", 0.0) < 0.5:
            return
        self.spec_tick = now
        over = bool(getattr(self, "ended_at", 0))
        live = [p for p in self.pods if p.addr and not p.down]
        asked = set()
        for pod in self.pods:
            watching = getattr(pod, "watching", None)
            if over or not pod.down or not pod.addr or not (pod.human or mode == "all"):
                if watching is not None:
                    pod.watching = None
                    if not over:
                        self.send(pod, b"C", b"")
                continue
            if watching not in live:
                # Whoever destroyed it, if it is still fighting; else the
                # one with the most kills; else the first.
                by = self.last_hit.get(pod.node, (0, 0.0))[0]
                kills = {}
                for _, thing, shooter in self.kills:
                    if shooter:
                        kills[shooter] = kills.get(shooter, 0) + 1
                watching = (next((p for p in live if p.node == by), None)
                            or max(live, key=lambda p: kills.get(p.node, 0), default=None))
                pod.watching = watching
            if watching is None:
                self.send(pod, b"C", b"'MECH DESTROYED")
                continue
            asked.add(watching)
            who = (watching.name or "POD %d" % watching.node).upper()[:12]
            if pod.respawn_at:
                left = max(0, int(pod.respawn_at - now + 0.99))
                line = "WATCHING %s - DROPPING IN %d" % (who, left)
            else:
                line = "OUT OF THE BATTLE - WATCHING %s" % who
            self.send(pod, b"C", line.encode("ascii", "replace"))
        for w in asked:
            self.send(w, b"S", b"")

    def respawn(self, pod, now):
        """A destroyed Mech drops in again where it began, as a centre's
        did: its MECH_CLASS to every pod, PLAYER_LINK to its own."""
        if getattr(self, "learn", None):
            self.learn.forget(pod.node)      # (its trail ends here: put back is no pass)
        pod.down, pod.respawn_at = False, 0.0
        pod.started, pod.moded, pod.firing = now, 0, False
        pod.swept = 0       # (a racer built again has its controls to learn again)
        # A racer is built again on its own pod only: the others still have
        # it, and a second 0xE4 for it takes every pod out of the race.
        racer = os.environ.get("HUB_OBJTYPE") == "12"
        if racer and pod.addr:
            # The old racer freed first (0xE8, the thing at +0x08: its class
            # teardown, then a free slot): 0xE4 only ORs its flags into a
            # thing's, so a racer wrecked a certain way - flags 0x07C0 set -
            # built again over itself stays wrecked, its pod silent.
            if os.environ.get("HUB_TEARDOWN"):
                self.send(pod, b"P", addressed(pkt(0xE8, 0x40, [(0x08, ">l", pod.node)]), pod.node))
        spot = self.back_on_track(pod) if racer and os.environ.get("HUB_RESPAWN_ON_TRACK") else None
        again = self.vehicle_pkt(pod, *spot) if spot else pod.mech_pkt
        pod.trail = []
        for other in self.pods:
            if other.addr and (other is pod or not racer):
                self.send(other, b"P", again)
        self.send(pod, b"P", addressed(pkt(0xED, 0x40, [
            (0x0A, "16s", self.link_name(pod)), (0x32, ">l", pod.node)]), pod.node))
        print("hub: pod %d drops in again at %.0f s%s" % (pod.node, now - self.t0,
              " at %.0f,%.0f" % spot[:2] if spot else ""), flush=True)

    def write_state(self, now, over=False):
        """The battle, for whoever draws it (--state): written whole and
        renamed, so a reader never sees half of it."""
        if not self.args.state:
            return
        credited = self.credited()
        pods = []
        for pod in self.pods:
            m = self.mechs.get(pod.node)
            kills = sum(1 for _, thing, shooter in credited if shooter == pod.node)
            deaths = sum(1 for _, thing, shooter in self.kills if thing == pod.node and shooter == 0)
            if os.environ.get("HUB_OBJTYPE") == "12":
                # A racer's: racers it wrecked, and its own wrecks (D4).
                kills, deaths = getattr(pod, "wrecked", 0), getattr(pod, "wrecks", 0)
            pods.append({"node": pod.node, "human": pod.human, "remote": pod.remote, "name": pod.name,
                         "vehicle": pod.vehicle,
                         "x": m.x if m else None, "y": m.y if m else None,
                         "heading": m.heading if m else None, "speed": (m.speed * 360.0) if m else 0,
                         "live": bool(m and now - m.seen < 3.0), "down": pod.down,
                         "joined": bool(pod.addr), "kills": kills, "deaths": deaths,
                         "hits_taken": self.hits.get((pod.node, pod.node), 0),
                         "zones": getattr(m, "zones_passed", 0) if m else 0,
                         "dist": round(getattr(m, "dist", 0.0), 1) if m else 0,
                         "score": round(getattr(m, "score", 0.0)) if m else 0})
            if getattr(self, "final", None) and pod.node in self.final:
                pods[-1]["place"], pods[-1]["zones"], pods[-1]["dist"], pods[-1]["score"] = self.final[pod.node]
        if not hasattr(self, "battle_id"):
            self.battle_id = "bt3-%x" % int(self.t0 * 1000)
            self.started_at = time.strftime("%Y-%m-%d %H:%M", time.localtime(self.t0))
        state = {"id": self.battle_id, "started": self.started_at, "scenario": self.args.scenario,
                 "t": round(now - self.t0, 1), "over": over,
                 "bounds": self.bounds, "pods": pods,
                 "events": [{"t": round(t, 1), "thing": thing, "by": shooter} for t, thing, shooter in credited]}
        if self.zones:
            # Red Planet: the places as they stand, the time left, and
            # whether the time has run out (the finish).
            state["places"] = (sorted(self.final, key=lambda n: self.final[n][0]) if getattr(self, "final", None)
                               else [p.node for p, _ in self.standings()])
            length = int(os.environ.get("HUB_GAME_HUNDREDTHS", "0")) / 100.0
            if length and getattr(self, "race_from", 0) and os.environ.get("HUB_EXIT_MISSION"):
                state["left"] = round(max(0.0, length - (now - self.race_from)), 1)
            state["finished"] = bool(getattr(self, "ended_at", 0))
        if not getattr(self, "_map_sent", False):
            state["map"] = [[round(x, 1), round(y, 1), c] for x, y, c in self.map_objects]
        tmp = self.args.state + ".tmp"
        try:
            with open(tmp, "w") as f:
                json.dump(state, f)
            os.replace(tmp, self.args.state)
        except OSError:
            pass

    def run(self):
        self.t0 = time.time()
        if self.args.console:
            self.console = console_view.TkConsole(self)
        self.launch()
        last_view = 0.0
        last_pilot = last_status = last_state = 0.0
        try:
            bt = os.environ.get("HUB_OBJTYPE", "1") != "12" and not os.environ.get("HUB_NO_RESULT")
            while ((self.args.seconds <= 0 or time.time() - self.t0 < self.args.seconds
                    or bt)          # (a 3.0 match with a length: until 12 s after its result)
                   and not (getattr(self, "ended_at", 0) and time.time() - self.ended_at > 12.0)):
                self.receive()
                self.flush()
                now = time.time()
                for pod in self.pods:
                    if pod.down and pod.respawn_at and now >= pod.respawn_at and pod.addr:
                        self.respawn(pod, now)
                    m = self.mechs.get(pod.node)
                    if (os.environ.get("HUB_OBJTYPE") == "12" and not pod.human and not pod.remote and pod.addr
                            and not pod.down and m and m.seen and now - m.seen > 8.0
                            and now - pod.started > self.args.settle + 8.0 and not getattr(self, "ended_at", 0)
                            and not os.environ.get("HUB_NORELAUNCH")):
                        self.relaunch(pod, now)
                self.spectate(now)
                self.race_end(now)
                if bt and self.args.seconds > 0 and now - self.t0 >= self.args.seconds:
                    self.match_end(now)
                if now - last_pilot >= (0.05 if self.course else 0.1):
                    self.learn_tick(now)
                    for pod in self.pods:
                        # (HUB_DRIVE_ALL: the CPU drives the cockpits too - for
                        # watching a race go by from a moving view.)
                        if (not pod.human or os.environ.get("HUB_DRIVE_ALL")) and pod.addr:
                            self.pilot(pod, now)
                        if getattr(self, "race_from", 0) and not getattr(self, "ended_at", 0):
                            self.restart_follow(pod, now)
                    last_pilot = now
                if self.console and now - last_view >= 0.1:
                    self.console.draw()
                    last_view = now
                if now - last_status >= 2.0:
                    self.status(now)
                    last_status = now
                if now - last_state >= 0.5:
                    self.write_state(now)
                    last_state = now
                procs = [p for p in self.pods if p.proc]
                if procs and all(p.proc.poll() is not None for p in procs):
                    print("hub: every pod has exited")
                    break
                if any(p.human and p.proc and p.proc.poll() is not None for p in self.pods):
                    print("hub: the cockpit was closed; the centre closes")
                    # A race run a while, closed with no time limit set:
                    # finished as it stood - its places, the careers.
                    if (os.environ.get("HUB_OBJTYPE") == "12" and getattr(self, "race_from", 0)
                            and not getattr(self, "ended_at", 0) and now - self.race_from > 60.0):
                        self.finish(now, "the cockpit closed")
                    break
                time.sleep(0.005)
        except KeyboardInterrupt:
            pass
        finally:
            if self.args.console_png:
                console_view.save_png(self, self.args.console_png, self.args.follow)
                print("hub: operator's view written to %s" % self.args.console_png)
            self.stop()
            self.write_state(time.time(), over=True)
            ms = [self.mechs[p.node] for p in self.pods if p.node in self.mechs]
            if len(ms) > 1:
                d = min(math.hypot(a.x - b.x, a.y - b.y)
                        for i, a in enumerate(ms) for b in ms[i + 1:])
                print("hub: closest two Mechs ended %.0f apart" % d)
            print("hub: relayed %d packets, %d of them to one pod; dropped %d forwarded"
                  % (self.relayed, self.unicast, self.forwards))
            for q in self.pods:
                if getattr(q, "xstats", None):
                    print("hub: pod %d crosshair on its foe %d of %d ticks" % (q.node, q.xstats[1], q.xstats[0]))
            for node in sorted(set(self.dealt) | set(self.dealt_ea)):
                print("hub: pod %d dealt %d hits (%d sent as 0xBA)" % (node, self.dealt_ea.get(node, 0), self.dealt.get(node, 0)))
            for kind, (presses, hit) in sorted(self.aimstats.items()):
                print("hub: aim %-15s %4d presses, %4d hits, %.2f a press" % (kind, presses, hit, hit / max(1, presses)))
            for (sender, thing), n in sorted(self.hits.items()):
                print("hub: pod %d reported %d damage to thing %d" % (sender, n, thing))
            for t, thing, shooter in self.kills:
                print("hub: at %.0f s pod %d's Mech was destroyed" % (t, thing))
            for pod in self.pods:
                print("hub: pod %d sent %s" % (pod.node, " ".join(
                    "%02X:%d" % (op, n) for op, n in sorted(pod.ops.items()))))


def main(argv):
    import argparse
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--scenario", default="BadLands-16")
    ap.add_argument("--bots", type=int, default=1)
    ap.add_argument("--human", action="store_true")
    ap.add_argument("--vehicles", default="0,8,12,30,34,4,26,13")
    ap.add_argument("--port", type=int, default=5170)
    ap.add_argument("--env", type=int, default=0, help="0 day, 1 dusk, 2 night")
    ap.add_argument("--seconds", type=float, default=0)
    ap.add_argument("--range-near", type=int, default=-1,
                    help="the welcome's +0x44, the haze's start (default: --range); Red Planet's console: 50")
    ap.add_argument("--range", type=int, default=None,
                    help="visibility range sent in 0xE5, each half")
    ap.add_argument("--settle", type=float, default=12.0,
                    help="seconds before a CPU pilot touches the controls")
    ap.add_argument("--fire-range", type=float, default=800.0)
    ap.add_argument("--rp-skill", type=int, choices=(1, 2, 3, 4), default=int(os.environ.get("HUB_RP_SKILL", "2") or 2),
                    help="Red Planet: the CPU racers' skill - 1 rookie, 2 regular, 3 veteran, 4 extreme")
    ap.add_argument("--bot-skill", type=int, choices=(1, 2, 3), default=int(os.environ.get("HUB_BOT_SKILL", "2") or 2),
                    help="3.0: the CPU pilots' skill - 1 rookie, 2 regular, 3 veteran")
    ap.add_argument("--heat", action="store_true", default=bool(os.environ.get("HUB_HEAT")),
                    help="3.0: heat on - overheating shuts a Mech down, cooks off its ammunition (the game's options bit 0)")
    ap.add_argument("--damage", type=float, default=float(os.environ.get("HUB_DAMAGE", "1") or 1),
                    help="3.0: each hit's damage times this (the 0xBA a shooter sends the owner); 1 the game's own")
    ap.add_argument("--arena", action="store_true",
                    help="start on open ground, on a ring, instead of drop points")
    ap.add_argument("--ring", type=float, default=150.0)
    ap.add_argument("--debug", action="store_true", help="print what each pilot sees")
    ap.add_argument("--console", action="store_true",
                    help="open the operator's view: the centre from above")
    ap.add_argument("--console-png", default="",
                    help="write the operator's view to a PNG when the run ends")
    ap.add_argument("--follow", action="store_true",
                    help="with --console-png, follow the fighting instead of the whole map")
    ap.add_argument("--names", default="", help="the pilots' names, the person first: Ace,Wolf,...")
    ap.add_argument("--paint", default="",
                    help="each Mech's paint, the person first: scheme x 10 + accent, e.g. 0,11,25")
    ap.add_argument("--state", default="", help="keep the battle as JSON in this file")
    ap.add_argument("--bin", default=os.environ.get("BATTLEPOD_BIN", ""),
                    help="where cockpit.exe and battlepod.exe are (default build/)")
    ap.add_argument("--logs", default="", help="where the pods' logs go (default build/)")
    ap.add_argument("--respawn", type=float, default=0,
                    help="seconds after a Mech is destroyed that it drops in again (0: never)")
    ap.add_argument("--remote", type=int, default=0,
                    help="seats for people on other PCs, after this PC's own and before the CPU pilots")
    ap.add_argument("--listen", default="127.0.0.1",
                    help="the address the hub takes pods on: 0.0.0.0 for pods on other PCs")
    ap.add_argument("--end-remote", action="store_true",
                    help="end the other PCs' cockpits with the battle (a centre's pods)")
    ap.add_argument("--human-args", default="",
                    help="more options for the person's cockpit only, e.g. --rio-port for a panel bridge")
    ap.add_argument("--pod-args", default="",
                    help="more options for every pod, e.g. peeks for a report")
    args = ap.parse_args(argv[1:])
    # Red Planet's own view unless told: the console's 50 to 450 (its
    # Game_Setup) - the haze that hides what the pod stops drawing, lists
    # that fit, Mars light. 3.0 keeps 500.
    if args.range is None:
        args.range = 450 if os.environ.get("HUB_OBJTYPE") == "12" else 500
        if os.environ.get("HUB_OBJTYPE") == "12" and args.range_near < 0:
            args.range_near = 50
    args.vehicles = [int(v) for v in args.vehicles.split(",")]
    while len(args.vehicles) < args.bots + args.remote + 1:
        args.vehicles.append(0)
    Hub(args).run()


if __name__ == "__main__":
    main(sys.argv)
