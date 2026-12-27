"""TeslaTech's own logic, without pods, games or a network.

    ..\\FirestormPlay\\python\\python.exe -m unittest discover -s teslatech\\tests -t .
    (or any Python 3.13 with Pillow; the bundled one finds teslatech\\vendor)

Each test runs in a throwaway data folder (TESLATECH_DATA)."""
import json
import os
import re
import shutil
import sys
import tempfile
import time
import unittest
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, ROOT)
TMP = tempfile.mkdtemp(prefix="tt-tests-")
os.environ["TESLATECH_DATA"] = os.path.join(TMP, "data")

import teslatech  # noqa: E402,F401
from teslatech.common import conf, updates  # noqa: E402


class Versions(unittest.TestCase):
    def test_order(self):
        self.assertTrue(updates.newer("0.1.10", "0.1.9"))
        self.assertTrue(updates.newer("1.0", "0.9.9"))
        self.assertFalse(updates.newer("0.1.0", "0.1.0"))
        self.assertFalse(updates.newer("0.1", "0.1.0"))


class Packages(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(dir=TMP)

    def test_build_and_read(self):
        path = updates.build(self.dir, "9.9.9", "notes here")
        m = updates.manifest(path)
        self.assertEqual(m["version"], "9.9.9")
        self.assertEqual(m["notes"], "notes here")
        with zipfile.ZipFile(path) as z:
            self.assertEqual(z.read("teslatech/VERSION").decode().strip(), "9.9.9")
            self.assertFalse(any("__pycache__" in n for n in z.namelist()))
        found = updates.find_packages([self.dir])
        self.assertEqual([f["version"] for f in found], ["9.9.9"])

    def test_not_a_package(self):
        bad = os.path.join(self.dir, updates.PREFIX + "1.0.zip")
        with zipfile.ZipFile(bad, "w") as z:
            z.writestr("manifest.json", json.dumps({"version": "1.0"}))       # no program in it
        self.assertIsNone(updates.manifest(bad))
        with open(os.path.join(self.dir, updates.PREFIX + "2.0.zip"), "wb") as f:
            f.write(b"not a zip")
        self.assertEqual(updates.find_packages([self.dir]), [])

    def test_stage(self):
        path = updates.build(self.dir, "9.9.8")
        root = tempfile.mkdtemp(dir=TMP)
        old = conf.ROOT
        conf.ROOT = root
        try:
            self.assertEqual(updates.stage(path), "9.9.8")
            new = os.path.join(root, "teslatech.new")
            self.assertTrue(os.path.isfile(os.path.join(new, "boot.py")))
            with open(os.path.join(new, "VERSION")) as f:
                self.assertEqual(f.read().strip(), "9.9.8")
        finally:
            conf.ROOT = old


class RedPlanet4Egg(unittest.TestCase):
    def test_egg(self):
        from teslatech.games import rp4
        seats = [{"address": "10.10.0.11", "pilot": "Ace", "vehicle": "speck", "color": "Yellow", "badge": "Flames"},
                 {"address": "10.10.0.12", "pilot": "Kodiak Jones", "vehicle": "bull", "color": "Red", "badge": "None"}]
        e = rp4.egg({"map": "otto", "minutes": "3", "time": "night", "weather": "fog"}, seats)
        lines = e.split("\r\n")
        self.assertIn("map=otto", lines)
        self.assertIn("length=180", lines)
        self.assertEqual([l for l in lines if l.startswith("pilot=")], ["pilot=10.10.0.11", "pilot=10.10.0.12"])
        self.assertIn("[BitMap::Large::Kodiak Jones]", lines)
        big = [l for l in lines if l.startswith("bitmap=") and len(l) == 7 + 32]
        self.assertGreaterEqual(len(big), 64)          # 32 rows of 128 dots for each pilot
        self.assertTrue(any(set(l[7:]) - {"0"} for l in big))

    def test_no_black_speck(self):
        from teslatech.games import rp4
        keys = [o[0] for o in rp4.schema()["seat"][0]["options"]]
        self.assertNotIn("blkspk", keys)               # it crashes the release


class RedPlanet4Cpu(unittest.TestCase):
    SEATS = [{"pod": 1, "address": "10.10.0.11", "pilot": "Comet", "vehicle": "speck", "color": "Blue", "badge": "None"}]

    def test_come_last_and_differ(self):
        from teslatech.games import rp4
        m = rp4.Match({"map": "burnt", "minutes": "3", "bots": "7", "skill": "3"}, list(self.SEATS))
        self.assertEqual([p.address for p in m.race.pods],
                         ["10.10.0.11"] + ["127.0.0.%d" % n for n in range(11, 18)])
        self.assertEqual(len({s["pilot"].lower() for s in m.seats}), 8)
        self.assertNotIn("Blue", [s["color"] for s in m.seats[1:]])
        self.assertEqual([r["cpu"] for r in m.board.values()], [False] + [True] * 7)
        self.assertNotIn("10.10.0.11", m.race.spare)   # a pod lost still ends the race

    def test_none(self):
        from teslatech.games import rp4
        m = rp4.Match({"map": "burnt", "minutes": "3"}, list(self.SEATS))
        self.assertIsNone(m.cpu)
        self.assertEqual(len(m.seats), 1)

    def test_check(self):
        from teslatech.games import rp4, rp4cpu
        rp4.check({"map": "burnt", "bots": "7"}, self.SEATS)
        with self.assertRaises(ValueError):
            rp4.check({"map": "burnt", "bots": "7"}, self.SEATS * 2)
        for k, _ in rp4.MAPS:
            if not rp4cpu.has_line(k):
                rp4.check({"map": k, "bots": "0"}, self.SEATS)
                with self.assertRaises(ValueError):
                    rp4.check({"map": k, "bots": "1"}, self.SEATS)

    def test_lines(self):
        import json
        import math
        from teslatech.games import rp4, rp4cpu
        for k, _ in rp4.MAPS:
            if rp4cpu.has_line(k):
                with open(os.path.join(rp4cpu.LINES, k + ".json")) as f:
                    legs = json.load(f)["legs"]
                self.assertEqual(len(legs), 3, k)
                for g in legs:
                    self.assertLess(max(math.dist(a[:3], b[:3]) for a, b in zip(g, g[1:])), 9, k)
                self.assertLess(math.dist(legs[2][-1][:3], legs[1][0][:3]), 45, k)     # it closes

    def test_steers_to_the_line(self):
        """A racer that goes where it is pushed: straight on from the line's start, then beside it."""
        from teslatech.games import rp4cpu
        leg = [[0.0, 0.0, -5.0 * i, 9.0, 9.0] for i in range(200)]
        d = rp4cpu.Driver([leg, leg], rp4cpu.SKILLS["3"])
        throttle, _, stick, _ = d.drive(0, (0, 0, -100), (0, 0, 0, 1), (0, 0, -20))
        self.assertEqual((throttle, stick), (1000, 500))
        self.assertGreater(d.drive(.03, (6, 0, -101), (0, 0, 0, 1), (0, 0, -20))[2], 600)      # off to the right: left
        self.assertLess(d.drive(.06, (-6, 0, -102), (0, 0, 0, 1), (0, 0, -20))[2], 400)
        d.drive(.09, (0, 0, -900), (0, 0, 0, 1), (0, 0, -20))                                   # let go elsewhere
        self.assertEqual(d.k, 180)

    def test_goes_on_without_a_lost_copy(self):
        import socket
        import struct
        import threading
        from teslatech.games import munga
        def game(srv, runs):
            c = srv.accept()[0]
            c.settimeout(.05)
            t = time.time()
            while time.time() - t < runs:
                try:
                    c.recv(65536)
                    c.sendall(munga.packet(5, 1, struct.pack("<iii", 2, munga.RUNNING, 0)))
                except OSError:
                    pass
            c.close()
        pods, old = ["127.0.0.61", "127.0.0.62"], munga.PORT
        srvs = [socket.create_server((a, 0)) for a in pods]
        srvs[1].close()
        munga.PORT = srvs[0].getsockname()[1]
        srvs[1] = socket.create_server((pods[1], munga.PORT))
        try:
            for spare, ok in ((pods[1:], True), ((), False)):
                for s, runs in zip(srvs, (9, 1.5)):
                    threading.Thread(target=game, args=(s, runs), daemon=True).start()
                r = munga.Race(pods, "", 1, spare=spare)
                self.assertEqual(bool(r.run()), ok)
        finally:
            munga.PORT = old
            for s in srvs:
                s.close()


class Receipts(unittest.TestCase):
    def test_receipt_and_escpos(self):
        from teslatech.console import receipts
        rows = [{"place": 1, "pod": 2, "pilot": "Ace", "vehicle": "Speck", "score": 1000, "kills": 1},
                {"place": 2, "pod": "CPU", "pilot": "Comet", "score": 900, "cpu": True}]
        im = receipts.receipt("BattleTech: Ultimate", rows[0], rows, {"score": "Score", "kills": "Kills"}, "Big City")
        self.assertEqual(im.width, 576)
        data = receipts.escpos(im)
        self.assertTrue(data.startswith(b"\x1b\x40\x1d\x76\x30\x00"))
        self.assertTrue(data.endswith(b"\x1d\x56\x42\x00"))   # the cut
        wb = data[6] | data[7] << 8
        self.assertEqual(wb, 72)                       # 576 dots, 8 a byte


class ServerResults(unittest.TestCase):
    """The pilots server's stats, on a roster of its own (no launcher needed)."""

    def make(self):
        from teslatech.server import main as srv
        s = srv.Server.__new__(srv.Server)
        roster = [{"id": "a1", "name": "Ace"}, {"id": "b2", "name": "Bea"}]
        store = {"r": roster}

        class Bay:
            def _read(self):
                return json.loads(json.dumps(store["r"]))

            def _write(self, r):
                store["r"] = r

        import threading

        class Pilots:
            lock = threading.Lock()
        s.bay, s.pilots = Bay(), Pilots()
        return s, store

    def test_counted_once_no_guests_or_cpu(self):
        s, store = self.make()
        res = {"id": "m1", "game": "ultimate", "standings": [
            {"pilot": "Ace", "pilot_id": "a1", "place": 1, "score": 9, "kills": 3, "deaths": 1},
            {"pilot": "Guest", "place": 2, "score": 5},
            {"pilot": "Von", "place": 3, "score": 1, "cpu": True}]}
        self.assertEqual(s.take_results(res)["counted"], ["Ace"])
        self.assertEqual(s.take_results(res)["counted"], [])                   # the same match again
        ace = next(p for p in store["r"] if p["id"] == "a1")
        st = ace["stats"]["firestorm"]                                          # Ultimate shares Firestorm's
        self.assertEqual((st["matches"], st["wins"], st["kills"], st["best"]), (1, 1, 3, 9))


class HubStandings(unittest.TestCase):
    def test_bt3_places_by_kills(self):
        from teslatech.games.bt3 import BT3
        BT3.mechs = classmethod(lambda cls: [("0", "Mad Cat")])
        state = {"pods": [{"node": 1, "remote": True, "name": "ACE", "vehicle": 0, "kills": 1, "deaths": 2},
                          {"node": 2, "remote": False, "name": "Wolf", "vehicle": 8, "kills": 3, "deaths": 0}]}
        rows = BT3.standings(state, [{"pod": 2, "pilot": "Ace"}])
        self.assertEqual([(r["pilot"], r["place"], r["score"]) for r in rows], [("Wolf", 1, 1500), ("Ace", 2, 500)])
        self.assertTrue(rows[0]["cpu"])


class ConsoleSetup(unittest.TestCase):
    def test_validation(self):
        from teslatech.console import main as cm
        c = cm.Console.__new__(cm.Console)
        c.game, c.match, c.setups = "rp4", None, {}
        c.save_state = lambda: None
        c.push_setup = c.prepare = c.bump = c.cancel_prepare = lambda *a: None
        ok = {"settings": {"map": "wise"}, "seats": {"2": {"pilot": "Ace", "vehicle": "speck"}}}
        self.assertEqual(c.match_setup(ok)["message"], "Sent to the pods")
        self.assertEqual(c.match["seats"]["2"]["color"], "Blue")           # the field's default filled in
        with self.assertRaises(ValueError):
            c.match_setup({"settings": {"map": "nowhere"}, "seats": {"1": {"pilot": "A"}}})
        with self.assertRaises(ValueError):
            c.match_setup({"seats": {"1": {"pilot": "Ace"}, "2": {"pilot": "ace"}}})      # one pilot, two pods
        with self.assertRaises(ValueError):
            c.match_setup({"seats": {}})

    def test_bots(self):
        """Firestorm's bots: each its skill, 'Mech and team, checked against the game's; other games have none."""
        from teslatech.console.main import Console
        sc = {"bots": {"max": 2, "default_skill": "3", "skills": [("3", "Regular"), ("6", "Veteran")]},
              "seat": [{"key": "vehicle", "options": [("12", "Archer")]}, {"key": "team", "options": [("0", "Blue"), ("1", "Red")]}]}
        self.assertEqual(Console.bots_of(sc, [{}, {"skill": "6", "vehicle": "12", "team": "1"}, {}]),
                         [{"skill": "3", "vehicle": "", "team": "0"}, {"skill": "6", "vehicle": "12", "team": "1"}])      # two at most
        for bad in ({"skill": "9"}, {"vehicle": "99"}, {"team": "7"}):
            with self.assertRaises(ValueError):
                Console.bots_of(sc, [bad])
        self.assertEqual(Console.bots_of({"seat": sc["seat"]}, [{}]), [])

    def test_mw4_launch(self):
        """What a Firestorm setup tells the game's console: a line per pilot and bot, and the options."""
        from teslatech.games import mw4
        sent = []

        class Con:
            link = type("L", (), {"state": staticmethod(lambda: {"param": {str(mw4.RADAR): "2"}})})()
            launch = staticmethod(sent.append)
            state = staticmethod(lambda: {"job": {"step": "failed"}})
        settings = {"mode": "15", "map": "m", "time_limit": "5", "heat": "1", "friendly_fire": "0", "limited_ammo": "0", "radar": "",
                    "bots": [{"skill": "6", "vehicle": "12", "team": "1"}, {"skill": "3", "vehicle": "", "team": "0"}]}
        m = mw4.MW4Match.__new__(mw4.MW4Match)
        m.phase, m.error, m.edition, m.con, m.settings = "ready", None, "test", Con, settings
        m.seats = [{"pod": 1, "pilot": "Ace", "vehicle": "40"}]
        m.clear_assignments = m._follow = lambda: None
        m._log = lambda *a: None
        m.console_pods = lambda: {mw4.pod_name(1): {"i": 0}}
        m.start()
        self.assertEqual([(x["kind"], x["mech"]) for x in sent[0]["lines"]], [("pod", 40), ("bot", "12"), ("bot", "random")])
        o = sent[0]["options"]
        self.assertEqual((o["heat"], o["friendly_fire"], o["unlimited_ammo"], o["splash"], o["radar"]), (1, 0, 1, 0, 2))
        m.phase, settings["radar"] = "ready", "0"
        m.start()
        self.assertEqual(sent[1]["options"]["radar"], 0)

    def test_sixteen_pods(self):
        """A centre of up to 16 pods: seats past the fourth, the defaults
        round again, and a game's own limit (MW4: 16 players, bots too)."""
        from teslatech.console import main as cm
        from teslatech.common import proto
        c = cm.Console.__new__(cm.Console)
        c.s = conf.Settings("console-test16.ini", cm.DEFAULTS)
        c.game, c.match, c.setups = "rp4", None, {}
        c.save_state = lambda: None
        c.push_setup = c.prepare = c.bump = c.cancel_prepare = lambda *a: None
        self.assertEqual(c.pod_count(), 4)
        c.s.set("centre", "pods", 40)
        self.assertEqual(c.pod_count(), proto.MAX_PODS)                       # 16 at most
        c.s.set("centre", "pods", 16)
        self.assertEqual(list(c.pod_numbers()), list(range(1, 17)))
        su = c.setup_for("rp4")
        self.assertEqual(len(su["seats"]), 16)
        self.assertEqual(su["seats"]["5"]["defaults"]["color"], su["seats"]["1"]["defaults"]["color"])
        r = c.match_setup({"settings": {"map": "wise"},
                           "seats": {"14": {"pilot": "Ace", "vehicle": "speck"}, "3": {"pilot": "Bo", "vehicle": "speck"}}})
        self.assertEqual(r["message"], "Sent to the pods")
        self.assertEqual(c.match["seats"]["14"]["pilot"], "Ace")
        c.s.set("centre", "pods", 4)
        c.match_setup({"settings": {"map": "wise"}, "seats": {"14": {"pilot": "Ace", "vehicle": "speck"},
                                                              "1": {"pilot": "Bo", "vehicle": "speck"}}})
        self.assertIsNone(c.match["seats"].get("14"))                         # not a pod of a 4-pod centre
        from teslatech import games
        ad = games.adapter("firestorm")
        if ad is not None:
            self.assertEqual(getattr(ad, "MAX_SEATS", None), 16)


class PhoneBay(unittest.TestCase):
    """The Mech Bay's phone page: its script names nothing the page has not got."""

    def test_page_and_script_agree(self):
        d = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "firestorm", "launcher", "mechbay")
        if not os.path.isdir(d):
            self.skipTest("no launcher beside this copy")
        page, script, style = (open(os.path.join(d, x), encoding="utf-8").read() for x in ("index.html", "mechbay.js", "mechbay.css"))
        ids = set(re.findall(r'\bid="([^"]+)"', page))
        used = set(re.findall(r'(?:\$|tell)\("#([\w-]*\w)"', script))
        self.assertGreater(len(used), 40)
        self.assertEqual(sorted(used - ids), [])
        classes = set(" ".join(re.findall(r'\bclass="([^"]+)"', page)).split())
        for c in re.findall(r'querySelectorAll\("\.([\w-]+)', script):
            self.assertIn(c, classes)
        for f in re.findall(r"url\(([^)]+)\)", style):
            self.assertTrue(os.path.isfile(os.path.join(d, f)), f)


def tearDownModule():
    shutil.rmtree(TMP, ignore_errors=True)


if __name__ == "__main__":
    unittest.main()
