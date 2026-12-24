"""TeslaTech on the console PC: the engine behind the kiosk.

It finds the pods (a "who" broadcast every 2 s, their beacons on UDP 5298),
keeps the centre's state - which game is chosen - and makes the pods follow
it, relays the operator's commands to a pod, and serves the kiosk's pages
and API to this PC only (127.0.0.1:8896). The kiosk itself is Microsoft
Edge in kiosk mode (no frame, no browser controls), started and kept
running by this program; [console] kiosk = 0 opens an ordinary app window
instead, for development.

API (JSON):
    GET  /api/state                 the centre: game, games, pods, models
    GET  /api/events                the same, pushed (server-sent events) on every change
    POST /api/select                {"game": id or null} - every in-service pod follows
    GET  /api/setup/<game>          the game's match setup: its settings and seats, and the last used
    GET  /api/pilots                the pilots who can be seated
    POST /api/match/setup           {"settings", "seats": {"1": {"pilot", ...} or null, ...}} - to the pods
    POST /api/match/launch          the set-up match starts on the seated pods
    POST /api/match/end             ends the running match early
    POST /api/match/again           back to the setup (the pods: stand by), for the next match
    GET  /api/pod/<key>/<what>      status | inputs | log - asked of the pod
    POST /api/pod/<key>/<command>   identify | test | service | config | app | power | reset
    POST /api/centre/shutdown       every pod, then this PC
    POST /api/console/app           {"action": "restart" | "exit"} (exit: to Windows)

    python -m teslatech.console.main [--windowed] [--no-browser]
"""
import ctypes
import json
import logging
import logging.handlers
import mimetypes
import os
import subprocess
import sys
import threading
import time
from concurrent.futures import ThreadPoolExecutor
from ctypes import wintypes
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import unquote, urlparse

from ..common import conf, proto
from ..common.games import GAMES, game
from .. import games
from . import pilots, updater

log = logging.getLogger("console")
HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.join(HERE, "web")

DEFAULTS = {
    "console": {"kiosk": "1", "browser": "", "monitor": "1", "spectator_monitor": "2"},
    "models": {"dir": "", "bt3": "atlas", "firestorm": "mad_cat", "ultimate": "daishi"},
    "printer": {"name": "", "width": "576", "cut": "1"},
    "server": {"url": "http://127.0.0.1:8770"},
    "volume": {"centre": "80"},                # podN: each pod's own level, 100 when unset
    "centre": {"pods": "4"},                   # how many pods this centre has, 1 to proto.MAX_PODS
}
EXIT_TO_WINDOWS, EXIT_RESTART = 3, 4
POD_GET = {"status", "inputs", "log", "settings"}
POD_POST = {"identify", "test", "service", "config", "app", "power", "reset", "settings"}


def setup_logging():
    h = logging.handlers.RotatingFileHandler(conf.data_path("logs", "console.log"), maxBytes=1 << 20,
                                             backupCount=3, encoding="utf-8")
    h.setFormatter(logging.Formatter("%(asctime)s %(levelname)s %(name)s: %(message)s"))
    root = logging.getLogger()
    root.setLevel(logging.INFO)
    root.addHandler(h)
    if sys.stderr:
        root.addHandler(logging.StreamHandler())


class Console:
    def __init__(self, windowed=False, browser=True):
        setup_logging()
        self.s = conf.Settings("console.ini", DEFAULTS)
        self.windowed = windowed or self.s.int("console", "kiosk", 1) == 0
        self.want_browser = browser
        self.lock = threading.RLock()
        self.changed = threading.Condition()
        self.seq = 0
        self.pods = {}                  # address -> {"beacon": {...}, "seen": t}
        self.pushed = {}                # address -> when its game was last pushed
        self.pool = ThreadPoolExecutor(8)
        st = self.load_state()
        self.game = st.get("game")
        self.setups = st.get("setups") or {}     # game -> its last setup {"settings", "seats"}
        self.match = None               # the match being set up, run, or just over
        self.uploads = pilots.Uploads(self.s)       # results on their way to the server
        self.updater = updater.Updater(self)         # updates from a USB stick, to the pods
        # Firestorm's pods and console have played a match since they were started. The shim lets go
        # of each mission's DirectDraw objects, so MW4 carries on from match to match; [mw4]
        # restart_between = 1 starts it afresh before each match after the first all the same.
        self.mw4_played = self._mw4_console_up()
        from ..games import hubgame
        hubgame.stop_left_hub()            # (a hub a console before this one started and lost)
        self.browser = None
        log.info("TeslaTech console, version %s, game %s", conf.version(), self.game)

    # ------------------------------------------------------------ kept across restarts
    def load_state(self):
        try:
            with open(conf.data_path("console-state.json"), encoding="utf-8") as f:
                return json.load(f)
        except (OSError, ValueError):
            return {}

    def save_state(self):
        tmp = conf.data_path("console-state.json.new")
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump({"game": self.game, "setups": self.setups}, f)
        os.replace(tmp, conf.data_path("console-state.json"))

    def bump(self):
        with self.changed:
            self.seq += 1
            self.changed.notify_all()

    # ------------------------------------------------------------ the pods
    def who_loop(self):
        s = proto.udp_socket()
        msg = proto.pack({"t": "tt-who", "v": proto.PROTO, "beacon": proto.BEACON_PORT})
        while True:
            try:
                s.sendto(msg, ("255.255.255.255", proto.WHO_PORT))
            except OSError:
                try:
                    s.sendto(msg, ("127.0.0.1", proto.WHO_PORT))     # no network: this PC's own pod
                except OSError:
                    pass
            time.sleep(2.0)
            self.bump()                 # online/offline changes with time alone

    def beacon_loop(self):
        s = proto.udp_socket(proto.BEACON_PORT)
        while True:
            data, (ip, _) = s.recvfrom(65536)
            m = proto.unpack(data)
            if not m or m.get("t") != "tt-pod" or not proto.lan(ip):
                continue
            with self.lock:
                # One PC heard at its own address and at 127.0.0.1 is one pod: keep the first.
                if ip.startswith("127.") and any(p["beacon"].get("name") == m.get("name")
                                                 for a, p in self.pods.items() if a != ip):
                    continue
                new = ip not in self.pods
                old = self.pods.get(ip, {}).get("beacon", {})
                self.pods[ip] = {"beacon": m, "seen": time.time()}
            if new:
                log.info("pod %s found at %s (%s)", m.get("num") or "(no number)", ip, m.get("name"))
            if new or {k: old.get(k) for k in ("state", "game", "service", "num")} != \
                    {k: m.get(k) for k in ("state", "game", "service", "num")}:
                self.bump()
            self.reconcile(ip, m)
            self.sync_volume(ip, m)

    def pod_volume(self, num):
        """A pod's volume: the centre's, times its own level."""
        return round(self.s.int("volume", "centre", 80) * self.s.int("volume", "pod%d" % num, 100) / 100)

    def volumes(self):
        return {"centre": self.s.int("volume", "centre", 80),
                "pods": {n: self.s.int("volume", "pod%d" % n, 100) for n in self.pod_numbers()}}

    def set_volume(self, body):
        if "centre" in body:
            self.s.set("volume", "centre", max(0, min(100, int(body["centre"]))))
        if "pod" in body:
            n = int(body["pod"])
            if not 1 <= n <= proto.MAX_PODS:
                raise ValueError("pods are 1 to %d" % proto.MAX_PODS)
            self.s.set("volume", "pod%d" % n, max(0, min(100, int(body.get("level", 100)))))
        self.pushed_volume = {}
        with self.lock:
            targets = [(ip, p["beacon"]) for ip, p in self.pods.items()]
        for ip, b in targets:
            self.sync_volume(ip, b)
        self.bump()
        return self.volumes()

    def sync_volume(self, ip, b):
        """A pod at another volume than it should be is told (at most every 5 s)."""
        n = b.get("num")
        if not n:
            return
        want = self.pod_volume(n)
        if b.get("volume") == want:
            return
        pv = getattr(self, "pushed_volume", {})
        if time.time() - pv.get(ip, 0) < 5:
            return
        pv[ip] = time.time()
        self.pushed_volume = pv
        self.pool.submit(self._pod_call, ip, "/volume", {"volume": want})

    def reconcile(self, ip, b):
        """A pod not showing the console's game is told it (at most every
        5 s): a pod that restarts or comes online late catches up by itself,
        and one still set up for, or finished with, another game follows
        the console's. A pod launching or in a game is left alone - ending
        a match is the operator's."""
        if not b.get("service", True) or not b.get("num"):
            return
        st, want = b.get("state"), self.game
        if st in (proto.LAUNCHING, proto.INGAME):
            return
        if st in (proto.SETUP, proto.ENDED) and b.get("game") == want:
            return
        if (b.get("game") or None) == want and (b.get("state") == proto.SELECTED) == bool(want):
            return
        if time.time() - self.pushed.get(ip, 0) < 5:
            return
        self.pushed[ip] = time.time()
        self.pool.submit(self._push_select, ip, want)

    def _push_select(self, ip, gid):
        try:
            proto.call(ip, "/select", {"game": gid}, timeout=15)    # (a pod stopping Firestorm's MW4 takes a few s)
        except (OSError, ValueError) as e:
            log.warning("pod at %s: select %s: %s", ip, gid, e)

    def pod_list(self):
        now = time.time()
        out = []
        with self.lock:
            items = list(self.pods.items())
        nums = {}
        for ip, p in items:
            n = p["beacon"].get("num") or 0
            if n and now - p["seen"] < proto.OFFLINE_AFTER:
                nums[n] = nums.get(n, 0) + 1
        for ip, p in items:
            b = p["beacon"]
            n = b.get("num") or 0
            online = now - p["seen"] < proto.OFFLINE_AFTER
            if not online and now - p["seen"] > 3600:
                continue                # long gone (a pod renumbered, a test PC)
            h = b.get("health") or {}
            warn = list(h.get("warnings") or [])
            if n and nums.get(n, 0) > 1:
                warn.insert(0, "two pods are number %d" % n)
            out.append({"key": ip, "address": ip, "num": n, "name": b.get("name"), "online": online,
                        "seen": int(now - p["seen"]), "state": b.get("state"), "game": b.get("game"),
                        "service": b.get("service", True), "pilot": b.get("pilot"), "version": b.get("version"),
                        "game_running": bool(b.get("game_running")), "updating": b.get("updating"),
                        "volume": b.get("volume"),
                        "warnings": warn, "errors": h.get("errors", 0), "controllers": h.get("controllers", 0),
                        "screens": h.get("screens", 0)})
        out.sort(key=lambda p: (p["num"] or 99, p["address"]))
        return out

    def stray(self):
        """Pods in a game this console is not running (the console restarted
        during a match, or a pod was left behind): their numbers."""
        busy = self.match and self.match["status"] in ("launching", "running")
        return [] if busy else [p["num"] for p in self.pod_list()
                                if p["online"] and p["num"] and p["state"] in (proto.LAUNCHING, proto.INGAME)]

    def reset_pods(self):
        """Every pod out of its game and back to the chosen game's splash."""
        n = 0
        for p in self.pod_list():
            if p["online"] and p["num"]:
                self.pool.submit(self._pod_call, p["address"], "/reset", {})
                n += 1
        if self.match and self.match["status"] in ("launching", "running"):
            try:
                self.match["runner"].end()
            except Exception:
                pass
        from ..games import hubgame
        hubgame.stop_left_hub()
        log.info("every pod reset")
        return {"message": "%d pod%s back to the splash" % (n, "" if n == 1 else "s")}

    def snapshot(self):
        return {"version": conf.version(), "game": self.game, "games": GAMES, "pods": self.pod_list(),
                "models": self.models(), "windowed": self.windowed, "seq": self.seq,
                "playable": sorted(games.ADAPTERS), "match": self.match_state(), "server": self.uploads.status(),
                "updates": self.updater.state(), "volume": self.volumes(),
                "stray": self.stray(), "camera": self.s.get("spectator", "camera", "0").strip() == "1",
                "pod_count": self.pod_count(), "max_pods": proto.MAX_PODS}

    def pod_count(self):
        """How many pods this centre has (Settings; 4 by default, 16 at most)."""
        st = getattr(self, "s", None)
        return max(1, min(proto.MAX_PODS, st.int("centre", "pods", 4) if st else 4))

    def pod_numbers(self):
        return range(1, self.pod_count() + 1)

    # ------------------------------------------------------------ what the operator does
    def select(self, gid):
        if gid and not game(gid):
            raise ValueError("no such game: %s" % gid)
        if self.match and self.match["status"] in ("launching", "running"):
            raise ValueError("a match is running: end it first")
        if self.game != gid and getattr(games.adapter(self.game), "MW4", False):
            self.stop_mw4_console()
        self.game = gid or None
        self.match = None
        self.save_state()
        log.info("game: %s", self.game)
        self.pushed.clear()
        with self.lock:
            targets = [(ip, p["beacon"]) for ip, p in self.pods.items()]
        for ip, b in targets:
            self.reconcile(ip, b)
        self.bump()
        if getattr(games.adapter(self.game), "MW4", False):
            threading.Thread(target=self._mw4_ahead, args=(self.game,), name="mw4-ahead", daemon=True).start()

    def _mw4_ahead(self, gid):
        """Firestorm or Ultimate chosen: the game's console started now for the pods in service, once their MW4
        is up (they start it at the choice) - its first start after power-on is the longest wait of a match's
        preparation, and the operator seating the pilots hides it. The setup finds it running for the same pods
        and keeps it (another set of pods: it starts again, as before). Nothing if a setup comes first."""
        from ..games import mw4
        until = time.time() + 90
        while True:
            if self.game != gid or self.match:
                return
            pods = sorted((p for p in self.pod_list() if p["num"] and p["online"] and p["service"]), key=lambda p: p["num"])
            if pods and all(p.get("game_running") for p in pods):
                break
            if time.time() > until:
                return
            time.sleep(1)
        time.sleep(3)                   # their MW4 listening
        with mw4.PREP_LOCK:
            if self.game != gid or self.match:
                return
            log.info("the game's console started ahead, for pods %s", ", ".join(str(p["num"]) for p in pods))
            mw4.start_console(gid, [{"pod": p["num"], "address": p["address"]} for p in pods])

    # ------------------------------------------------------------ matches
    def setup_for(self, gid):
        ad = games.adapter(gid)
        if not ad:
            raise ValueError("%s cannot be set up from here yet" % (game(gid) or {}).get("name", gid))
        sc = ad.schema()
        last = self.setups.get(gid) or {}
        settings = {f["key"]: f["default"] for f in sc["settings"]}
        settings.update({k: v for k, v in (last.get("settings") or {}).items() if k in settings})
        seats = {}
        sd = sc.get("seat_defaults") or [{}]
        for n in self.pod_numbers():
            d = {f["key"]: f["default"] for f in sc["seat"]}
            d.update(sd[(n - 1) % len(sd)])         # (a game's defaults go round again past its list)
            seats[str(n)] = {"defaults": d, "last": (last.get("seats") or {}).get(str(n))}
        return {"game": gid, "schema": sc, "settings": settings, "seats": seats}

    def match_setup(self, body):
        gid = self.game
        ad = games.adapter(gid)
        if not ad:
            raise ValueError("choose a game that can be set up")
        if self.match and self.match["status"] in ("launching", "running"):
            raise ValueError("a match is running")
        sc = ad.schema()
        settings = {}
        for f in sc["settings"]:
            v = str((body.get("settings") or {}).get(f["key"], f["default"]))
            if f["type"] == "choice" and v not in [o[0] for o in f["options"]]:
                raise ValueError("%s: no such choice %s" % (f["label"], v))
            settings[f["key"]] = v
        seats, names = {}, set()
        for n in self.pod_numbers():
            raw = (body.get("seats") or {}).get(str(n))
            if not raw or not str(raw.get("pilot") or "").strip():
                seats[str(n)] = None
                continue
            name = " ".join(str(raw["pilot"]).split())[:int(sc.get("name_len") or 20)]
            if name.lower() in names:
                raise ValueError("%s is in two pods" % name)
            names.add(name.lower())
            seat = {"pilot": name, "pilot_id": raw.get("pilot_id")}
            for f in sc["seat"]:
                v = str(raw.get(f["key"], f["default"]))
                if f["type"] == "choice" and v not in [o[0] for o in f["options"]]:
                    raise ValueError("pod %d, %s: no such choice %s" % (n, f["label"], v))
                seat[f["key"]] = v
            seats[str(n)] = seat
        if not names:
            raise ValueError("seat at least one pilot")
        most = getattr(ad, "MAX_SEATS", None)
        bots = int(settings.get("bots") or 0) if str(settings.get("bots") or "0").isdigit() else 0
        if most and len(names) + bots > most:
            raise ValueError("%s takes %d players at most, CPU pilots included" % ((game(gid) or {}).get("name", gid), most))
        self.setups[gid] = {"settings": settings, "seats": seats}
        self.save_state()
        self.cancel_prepare()
        mapf = next((f for f in sc["settings"] if f["key"] == "map"), None)
        map_name = next((o[1] for o in (mapf or {}).get("options", []) if str(o[0]) == settings.get("map")), "")
        self.match = {"game": gid, "status": "setup", "settings": settings, "seats": seats, "runner": None,
                      "results": None, "columns": sc.get("scoreboard") or {"score": "Score"}, "map_name": map_name}
        self.push_setup()
        self.prepare()
        self.bump()
        return {"message": "Sent to the pods"}

    def seated(self, m):
        """The seated pods with their addresses, in pod order."""
        pods = {p["num"]: p for p in self.pod_list() if p["num"] and p["online"] and p["service"]}
        out = []
        for n in self.pod_numbers():
            seat = m["seats"].get(str(n))
            if not seat:
                continue
            p = pods.get(n)
            if not p:
                raise ValueError("pod %d (%s) is not ready: offline or out of service" % (n, seat["pilot"]))
            out.append(dict(seat, pod=n, address=p["address"]))
        return out

    def prepare(self):
        """A game whose pods get ready at setup (Firestorm, Ultimate): its
        match made now, getting the pods and the game's console ready."""
        m = self.match
        ad = games.adapter(m["game"])
        if not getattr(ad, "MW4", False):
            return
        try:
            seats = self.seated(m)
        except ValueError as e:
            m["prep_error"] = str(e)
            return
        m["launched"] = seats
        m["runner"] = ad.Match(m["settings"], seats, on_change=self._match_changed)
        fresh = self.mw4_restart()
        if fresh:
            self.stop_mw4_console()
            self.mw4_played = False

        def ready(seat):
            return any(p["num"] == seat["pod"] and p["online"] and p.get("game_running") for p in self.pod_list())
        m["runner"].prepare(ready, fresh=fresh)

    @staticmethod
    def _mw4_console_up():
        try:
            from ..games import mw4
            return bool(mw4.console_procs())
        except Exception:
            return False

    def cancel_prepare(self):
        """A preparation still going (the pods' game, the game's console)
        stands down for a newer setup."""
        r = self.match and self.match.get("runner")
        if r and self.match["status"] == "setup" and hasattr(r, "prepare"):
            r.stop_flag = True

    def stop_mw4_console(self):
        from ..games import mw4
        procs = mw4.console_procs()
        if procs:
            log.info("closing the game's console")
            subprocess.run(["taskkill", "/F"] + sum([["/PID", str(p["pid"])] for p in procs], []),
                           capture_output=True, creationflags=0x08000000)

    def push_setup(self):
        """Each pod its seat: its pilot and ride on its splash, or none."""
        m = self.match
        ad = games.adapter(m["game"])
        for p in self.pod_list():
            if not p["num"] or not p["online"] or not p["service"]:
                continue
            seat = m["seats"].get(str(p["num"]))
            shown = dict(ad.describe_seat(seat), pilot=seat["pilot"]) if seat else None
            fresh = bool(getattr(ad, "MW4", False) and self.mw4_restart())
            self.pool.submit(self._pod_call, p["address"], "/setup", {"game": m["game"], "seat": shown,
                                                                     "match": m["settings"], "fresh": fresh})

    def mw4_restart(self):
        """Firestorm's pods and console started afresh for this match: only if asked to."""
        return self.mw4_played and self.s.get("mw4", "restart_between", "0").strip() == "1"

    def _pod_call(self, ip, path, body):
        try:
            return proto.call(ip, path, body, timeout=15)
        except (OSError, ValueError) as e:
            log.warning("pod at %s: %s: %s", ip, path, e)

    def match_launch(self):
        m = self.match
        if not m or m["status"] not in ("setup", "ended"):
            raise ValueError("send a setup to the pods first")
        ad = games.adapter(m["game"])
        if getattr(ad, "MW4", False):
            if not m.get("runner"):
                raise ValueError(m.get("prep_error") or "send the setup to the pods again")
            m["runner"].start()         # (refuses until the pods are ready)
            self.mw4_played = True
            seats = m["launched"]
            m["status"] = "launching"
            m["results"] = None
            threading.Thread(target=self._records, args=(m,), daemon=True).start()
        else:
            seats = self.seated(m)
            # The match first (a hub the pods join is up before they come), then the pods.
            m["status"] = "launching"
            m["launched"] = seats
            m["results"] = None
            m["runner"] = ad.Match(m["settings"], seats, on_change=self._match_changed)
            m["runner"].start()
        try:
            for s in seats:
                proto.call(s["address"], "/launch", {"run": m["runner"].pod_run(s)}, timeout=20)
        except (OSError, ValueError) as e:
            m["runner"].end()
            raise ValueError("pod %d could not start its game: %s" % (s["pod"], e))
        log.info("launched %s: %s", m["game"], ", ".join("%d %s" % (s["pod"], s["pilot"]) for s in seats))
        self.bump()
        return {"message": "Launching"}

    def _records(self, m):
        """Firestorm's scoreboard: a seated pod's match record, as its MW4
        writes it, while the match goes."""
        r = m["runner"]
        since = r.launched_at - 5
        while self.match is m and m["status"] in ("launching", "running"):
            self.take_record(m, since)
            time.sleep(4)

    def take_record(self, m, since, final=False):
        """A seated pod's match record to the scoreboard; True once one is
        found (final: one written since the match ended)."""
        r = m["runner"]
        for s in m["launched"]:
            try:
                rec = proto.call(s["address"], "/record?since=%d" % since, timeout=5).get("record")
            except (OSError, ValueError):
                continue
            if rec and (not final or rec.get("id") != getattr(r, "record_id", None)):
                r.take_record(rec)
                r.record_id = rec.get("id")
                return True
        return False

    def _match_changed(self):
        m = self.match
        r = m and m.get("runner")
        if not r:
            return
        if r.phase == "running" and m["status"] == "launching":
            m["status"] = "running"
            for s in m["launched"]:
                self.pool.submit(self._pod_call, s["address"], "/ingame", {})
        if r.phase == "ended" and m["status"] in ("launching", "running"):
            ran = m["status"] == "running"
            m["status"] = "ended"
            self.finish(m, ran)
        self.bump()

    def finish(self, m, ran=True):
        """The match is over: every racer's place and score to its pod, and
        the results kept (for the server, and the receipts). A match ended
        before it ever ran (the pods' game never joined) has no results: no
        places, nothing for the server - every pilot would have 'won' it."""
        r = m["runner"]
        error = r.error or (None if ran else "The match ended before it started")
        if ran and getattr(r, "launched_at", None):
            # Firestorm's: the pods write their match record as the match ends - a second or so
            # after the console says it is over. (A match with no hit at all writes none.)
            until = time.time() + 25
            while time.time() < until and not self.take_record(m, r.launched_at - 5, final=True):
                time.sleep(1.5)
        standings = r.standings()
        of = len(standings)
        for row in standings:                   # each pilot's id, for the server's stats
            seat = next((s for s in m["launched"] if s["pod"] == row.get("pod")), None)
            if seat and seat.get("pilot_id"):
                row["pilot_id"] = seat["pilot_id"]
        m["results"] = {"id": "%s-%x" % (m["game"], int(time.time() * 1000)), "game": m["game"],
                        "settings": m["settings"], "map_name": m.get("map_name", ""),
                        "ended": time.strftime("%Y-%m-%d %H:%M:%S"), "error": error, "standings": standings}
        if not error and any(not row.get("cpu") for row in standings):
            self.uploads.add(m["results"])      # to the server, now or when it answers
        for s in m["launched"]:
            row = next((x for x in standings if x["pod"] == s["pod"]), None)
            body = {"place": row["place"], "of": of, "score": row["score"]} if row and not error else {}
            self.pool.submit(self._pod_call, s["address"], "/end", body)
        try:
            path = conf.data_path("results", time.strftime("%Y%m%d-%H%M%S-") + m["game"] + ".json")
            with open(path, "w", encoding="utf-8") as f:
                json.dump(m["results"], f, indent=1)
            log.info("results: %s", path)
        except OSError as e:
            log.warning("could not keep the results: %s", e)

    def match_end(self):
        m = self.match
        if not m or m["status"] not in ("launching", "running"):
            raise ValueError("no match is running")
        m["runner"].end()
        return {"message": "Ending the match"}

    def match_again(self):
        m = self.match
        if not m or m["status"] in ("launching", "running"):
            raise ValueError("no match to set up again")
        self.cancel_prepare()
        m["status"], m["runner"], m["results"] = "setup", None, None
        self.push_setup()
        self.prepare()
        self.bump()
        return {}

    def match_state(self):
        m = self.match
        if not m:
            return None
        r = m.get("runner")
        views = []
        if m["status"] in ("launching", "running") and getattr(games.adapter(m["game"]), "POD_VIEW", False):
            # the pilots' own views for the spectator's screen, straight from each pod
            views = [{"pod": s["pod"], "pilot": s["pilot"], "url": "http://%s:%d/view.mjpg" % (s["address"], proto.POD_PORT)}
                     for s in m.get("launched") or []]
        return {"game": m["game"], "status": m["status"], "settings": m["settings"], "seats": m["seats"],
                "run": r.state() if r else None, "results": m.get("results"), "columns": m.get("columns"),
                "map_name": m.get("map_name", ""), "prep_error": m.get("prep_error"), "views": views}

    # ------------------------------------------------------------ receipts
    def receipt(self, i):
        """The picture of the receipt for line i of the last results."""
        from . import receipts
        m = self.match
        res = m and m.get("results")
        rows = (res or {}).get("standings") or []
        if not 0 <= i < len(rows):
            raise ValueError("no such player in the results")
        if rows[i].get("cpu"):
            raise ValueError("no receipts for CPU pilots")
        return receipts.receipt((game(m["game"]) or {}).get("name", m["game"]), rows[i], rows, m.get("columns"),
                                m.get("map_name", ""), self.s.int("printer", "width", 576))

    def print_receipt(self, i):
        from . import receipts
        name = self.s.get("printer", "name")
        if not name:
            raise ValueError("choose the receipt printer first (Settings, Receipt printer)")
        im = self.receipt(i)
        receipts.send_raw(name, receipts.escpos(im, self.s.int("printer", "cut", 1) == 1),
                          "Receipt - %s" % self.match["results"]["standings"][i].get("pilot"))
        log.info("receipt printed on %s", name)
        return {"message": "Printing"}

    def pod_address(self, key):
        with self.lock:
            if key in self.pods:
                return key
            for ip, p in self.pods.items():
                if str(p["beacon"].get("num")) == key:
                    return ip
        raise ValueError("no pod %s" % key)

    def centre_shutdown(self):
        log.info("shutting the centre down")
        for p in self.pod_list():
            if p["online"]:
                self.pool.submit(proto.call, p["address"], "/power", {"action": "shutdown"})
        if os.environ.get("TESLATECH_NO_POWER"):
            return {"message": "pods told; this PC left on (TESLATECH_NO_POWER)"}

        def me():
            time.sleep(20)              # the pods first
            subprocess.Popen(["shutdown", "/s", "/t", "0"], creationflags=0x08000000)
        threading.Thread(target=me, daemon=True).start()
        return {"message": "the pods are shutting down; this PC follows in 20 seconds"}

    def console_app(self, action):
        code = {"restart": EXIT_RESTART, "exit": EXIT_TO_WINDOWS}.get(action)
        if code is None:
            raise ValueError("restart or exit")
        log.info("asked to %s", action)

        def go():
            time.sleep(0.4)
            self.close_browser()
            os._exit(code)
        threading.Thread(target=go, daemon=True).start()

    # ------------------------------------------------------------ the 3D models
    def models_dir(self):
        d = self.s.get("models", "dir")
        if not d:
            d = os.path.join(conf.ROOT, "game", "profiles", "mechbay", "models")
            if not os.path.isdir(d):        # development: the release beside the repo
                d = os.path.join(os.path.dirname(conf.ROOT), "FirestormPlay", "game", "profiles", "mechbay", "models")
        return d

    # The game's own model shown for it when [models] names none (tools/podgltf.py's, in models\<game>\).
    DEFAULT_MODELS = {"bt3": "bt3/madcat-33", "redplanet": "redplanet/racer05", "rp4": "rp4/bu-flames"}

    def models(self):
        out = {}
        d = self.models_dir()
        for g in GAMES:
            name = self.s.get("models", g["id"]) or self.DEFAULT_MODELS.get(g["id"], "")
            if name and os.path.isfile(os.path.join(d, name + ".glb")):
                out[g["id"]] = "/models/%s.glb" % name
        return out

    # ------------------------------------------------------------ the kiosk window
    def edge(self):
        p = self.s.get("console", "browser")
        for c in ([p] if p else []) + [os.path.expandvars(r"%ProgramFiles(x86)%\Microsoft\Edge\Application\msedge.exe"),
                                       os.path.expandvars(r"%ProgramFiles%\Microsoft\Edge\Application\msedge.exe")]:
            if c and os.path.isfile(c):
                return c
        return None

    def open_browser(self):
        exe = self.edge()
        if not exe:
            log.error("no Microsoft Edge: the kiosk cannot be shown")
            return
        url = "http://127.0.0.1:%d/" % proto.CONSOLE_PORT
        args = [exe, "--user-data-dir=" + conf.data_path("edge", "x").rstrip("x"), "--no-first-run",
                "--no-default-browser-check", "--disable-features=Translate,msEdgeSidebarV2",
                "--autoplay-policy=no-user-gesture-required"]
        if self.windowed:
            args += ["--app=" + url, "--window-size=1600,900", "--window-position=40,40"]
        else:
            args += ["--kiosk", url, "--edge-kiosk-type=fullscreen"]
        self.browser = subprocess.Popen(args)
        log.info("the kiosk window: %s", "an app window" if self.windowed else "Edge kiosk mode")

    @staticmethod
    def kiosk_windows():
        """The kiosk's windows: Edge's, titled as the page is ("Console").
        (The msedge.exe started hands its window to another process and
        may exit at once, so the window is looked for, not the process.)"""
        user32, kernel32 = ctypes.windll.user32, ctypes.windll.kernel32
        found = []
        PROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

        def cb(h, lp):
            if not user32.IsWindowVisible(h):
                return True
            t = ctypes.create_unicode_buffer(256)
            user32.GetWindowTextW(h, t, 256)
            if t.value != "Console" and not t.value.startswith("Console - "):
                return True
            pid = wintypes.DWORD()
            user32.GetWindowThreadProcessId(h, ctypes.byref(pid))
            hp = kernel32.OpenProcess(0x1000, False, pid.value)         # PROCESS_QUERY_LIMITED_INFORMATION
            if hp:
                buf, n = ctypes.create_unicode_buffer(520), wintypes.DWORD(520)
                if kernel32.QueryFullProcessImageNameW(hp, 0, buf, ctypes.byref(n)) and                         buf.value.lower().endswith("msedge.exe"):
                    found.append((h, pid.value))
                kernel32.CloseHandle(hp)
            return True

        user32.EnumWindows(PROC(cb), 0)
        return found

    def close_browser(self):
        post = ctypes.windll.user32.PostMessageW
        post.argtypes = [wintypes.HWND, wintypes.UINT, wintypes.WPARAM, wintypes.LPARAM]
        for h, pid in self.kiosk_windows():
            post(h, 0x0010, 0, 0)       # WM_CLOSE
        for h in self.windows_titled("Spectator"):
            post(h, 0x0010, 0, 0)

    def browser_loop(self):
        """The kiosk must always be there: Edge closed (Alt+F4, a crash) is
        opened again. In development, closing it ends the console."""
        time.sleep(0.5)
        if not self.kiosk_windows():    # one left open by an earlier run is used as it is
            self.open_browser()
        missing, waited = 0, 0
        while True:
            time.sleep(2)
            if self.kiosk_windows():
                missing, waited = 0, 99
                continue
            if waited < 15:             # still opening
                waited += 2
                continue
            missing += 1
            if missing < 2:
                continue
            if self.windowed:
                log.info("the window was closed")
                os._exit(0)
            log.warning("the kiosk window is gone; opening it again")
            self.open_browser()
            missing, waited = 0, 0

    # ------------------------------------------------------------ serving the kiosk
    def serve(self):
        con = self

        class H(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def reply(self, code, obj):
                body = json.dumps(obj).encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(body)

            def file(self, path):
                try:
                    with open(path, "rb") as f:
                        body = f.read()
                except OSError:
                    return self.reply(404, {"error": "not found"})
                ctype = mimetypes.guess_type(path)[0] or "application/octet-stream"
                if path.endswith(".js"):
                    ctype = "text/javascript"
                elif path.endswith(".glb"):
                    ctype = "model/gltf-binary"
                self.send_response(200)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-cache")
                self.end_headers()
                self.wfile.write(body)

            def events(self):
                self.send_response(200)
                self.send_header("Content-Type", "text/event-stream")
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                seen = -1
                try:
                    while True:
                        with con.changed:
                            if con.seq == seen:
                                con.changed.wait(5)
                            seen = con.seq
                        self.wfile.write(b"data: " + json.dumps(con.snapshot()).encode("utf-8") + b"\n\n")
                        self.wfile.flush()
                except OSError:
                    pass

            def do_GET(self):
                u = urlparse(self.path)
                p = unquote(u.path)
                if p == "/api/state":
                    return self.reply(200, con.snapshot())
                if p == "/api/events":
                    return self.events()
                if p.startswith("/api/pod/"):
                    parts = p.split("/")
                    if len(parts) == 5 and parts[4] in POD_GET:
                        try:
                            ip = con.pod_address(parts[3])
                            q = "?" + u.query if u.query else ""
                            return self.reply(200, proto.call(ip, "/" + parts[4] + q, timeout=4))
                        except (OSError, ValueError) as e:
                            return self.reply(502, {"error": str(e)})
                    return self.reply(404, {"error": "no such thing"})
                if p == "/api/pilots":
                    return self.reply(200, {"pilots": pilots.load(con.s), "server": con.uploads.status()})
                if p.startswith("/api/setup/"):
                    try:
                        return self.reply(200, con.setup_for(p.split("/")[3]))
                    except ValueError as e:
                        return self.reply(400, {"error": str(e)})
                if p.startswith("/art/"):           # the games' pictures: <root>/<game>/art/...
                    parts = [x for x in p.split("/")[2:] if x not in ("", ".", "..")]
                    if len(parts) >= 2 and parts[0] in games.ADAPTERS:
                        return self.file(os.path.join(conf.find_dir(parts[0], "art"), *parts[1:]))
                    return self.reply(404, {"error": "not found"})
                if p == "/api/printers":
                    from . import receipts
                    try:
                        names = receipts.printers()
                    except OSError:
                        names = []
                    return self.reply(200, {"printers": names, "chosen": con.s.get("printer", "name"),
                                            "width": con.s.int("printer", "width", 576)})
                if p == "/api/receipt.png":
                    from urllib.parse import parse_qs
                    import io
                    try:
                        im = con.receipt(int(parse_qs(u.query).get("i", ["0"])[0]))
                    except ValueError as e:
                        return self.reply(400, {"error": str(e)})
                    buf = io.BytesIO()
                    im.save(buf, "PNG")
                    body = buf.getvalue()
                    self.send_response(200)
                    self.send_header("Content-Type", "image/png")
                    self.send_header("Content-Length", str(len(body)))
                    self.send_header("Cache-Control", "no-store")
                    self.end_headers()
                    self.wfile.write(body)
                    return
                if p == "/api/spectator/map":
                    r = con.match and con.match.get("runner")
                    return self.reply(200, r.map_data() if r and hasattr(r, "map_data") else {})
                if p.startswith("/models/"):
                    root = os.path.normpath(con.models_dir())
                    full = os.path.normpath(os.path.join(root, *[x for x in p[8:].split("/") if x not in ("", ".", "..")]))
                    if not full.startswith(root + os.sep):
                        return self.reply(403, {"error": "no"})
                    return self.file(full)
                rel = "index.html" if p in ("/", "") else p.lstrip("/")
                full = os.path.normpath(os.path.join(WEB, rel))
                if not full.startswith(WEB):
                    return self.reply(403, {"error": "no"})
                return self.file(full)

            def do_POST(self):
                p = urlparse(self.path).path
                try:
                    n = int(self.headers.get("Content-Length") or 0)
                    body = json.loads(self.rfile.read(n).decode("utf-8") or "{}") if n else {}
                    if p == "/api/select":
                        con.select(body.get("game"))
                        return self.reply(200, {"ok": True, "game": con.game})
                    if p == "/api/pods/reset":
                        return self.reply(200, dict({"ok": True}, **con.reset_pods()))
                    if p == "/api/volume":
                        return self.reply(200, dict({"ok": True}, **con.set_volume(body)))
                    if p == "/api/update/install":
                        return self.reply(200, dict({"ok": True}, **con.updater.install()))
                    if p.startswith("/api/pod/") and p.endswith("/update"):
                        out = con.updater.push(p.split("/")[3])
                        con.bump()
                        return self.reply(200, out)
                    if p.startswith("/api/pod/"):
                        parts = p.split("/")
                        if len(parts) == 5 and parts[4] in POD_POST:
                            ip = con.pod_address(parts[3])
                            out = proto.call(ip, "/" + parts[4], body, timeout=5)
                            con.bump()
                            return self.reply(200, out)
                    if p == "/api/match/setup":
                        return self.reply(200, dict({"ok": True}, **con.match_setup(body)))
                    if p == "/api/match/launch":
                        return self.reply(200, dict({"ok": True}, **con.match_launch()))
                    if p == "/api/match/end":
                        return self.reply(200, dict({"ok": True}, **con.match_end()))
                    if p == "/api/match/again":
                        return self.reply(200, dict({"ok": True}, **con.match_again()))
                    if p == "/api/print":
                        return self.reply(200, dict({"ok": True}, **con.print_receipt(int(body.get("i", -1)))))
                    if p == "/api/printer":
                        if "name" in body:
                            con.s.set("printer", "name", str(body["name"] or ""))
                        if str(body.get("width", "")) in ("384", "512", "576"):
                            con.s.set("printer", "width", body["width"])
                        return self.reply(200, {"ok": True})
                    if p == "/api/centre/pods":            # how many pods the centre has
                        n = int(body.get("pods", 0))
                        if not 1 <= n <= proto.MAX_PODS:
                            raise ValueError("a centre has 1 to %d pods" % proto.MAX_PODS)
                        con.s.set("centre", "pods", n)
                        con.bump()
                        return self.reply(200, {"ok": True})
                    if p == "/api/spectator/camera":       # Firestorm's and Ultimate's own camera (games/mw4.py)
                        con.s.set("spectator", "camera", "1" if body.get("on") else "0")
                        con.bump()
                        return self.reply(200, {"ok": True})
                    if p == "/api/centre/shutdown":
                        return self.reply(200, dict({"ok": True}, **con.centre_shutdown()))
                    if p == "/api/console/app":
                        con.console_app(body.get("action"))
                        return self.reply(200, {"ok": True})
                    self.reply(404, {"error": "no such command"})
                except ValueError as e:
                    self.reply(400, {"error": str(e)})
                except OSError as e:
                    self.reply(502, {"error": "the pod did not answer: %s" % e})
                except Exception as e:
                    log.exception("POST %s", p)
                    self.reply(500, {"error": str(e)})

        srv = ThreadingHTTPServer(("127.0.0.1", proto.CONSOLE_PORT), H)
        srv.daemon_threads = True
        log.info("the kiosk's pages on http://127.0.0.1:%d/", proto.CONSOLE_PORT)
        srv.serve_forever()

    # ------------------------------------------------------------ the spectator's screen
    def spectator_monitor(self):
        """The console's second monitor (the spectator's), or None."""
        from ..common import sysinfo
        n = self.s.int("console", "spectator_monitor", 2)
        return next((m for m in sysinfo.monitors() if m["n"] == n and n > 1), None)

    def open_spectator(self):
        """The spectator's screen: its own Edge app window, full screen on the
        second monitor ([console] spectator_monitor; 0 for none). With one
        monitor (development), a window on the first."""
        exe = self.edge()
        mon = self.spectator_monitor()
        if not exe or (not mon and not self.windowed):
            return False
        url = "http://127.0.0.1:%d/spectator.html" % proto.CONSOLE_PORT
        args = [exe, "--user-data-dir=" + conf.data_path("edge-spectator", "x").rstrip("x"), "--no-first-run",
                "--no-default-browser-check", "--disable-features=Translate,msEdgeSidebarV2",
                "--autoplay-policy=no-user-gesture-required", "--app=" + url]
        if mon:
            args += ["--window-position=%d,%d" % (mon["x"], mon["y"]), "--window-size=%d,%d" % (mon["w"], mon["h"]),
                     "--start-fullscreen"]
        else:
            args += ["--window-position=120,120", "--window-size=1280,720"]
        subprocess.Popen(args)
        log.info("the spectator's screen: %s", "monitor %d" % mon["n"] if mon else "a window")
        return True

    def spectator_loop(self):
        """Kept open, as the kiosk is."""
        time.sleep(1.5)
        if self.s.int("console", "spectator_monitor", 2) == 0:
            return
        if not self.windows_titled("Spectator"):
            if not self.open_spectator():
                return
        missing = 0
        while True:
            time.sleep(3)
            if self.windows_titled("Spectator"):
                missing = 0
                continue
            missing += 1
            if missing >= 3 and not self.windowed:
                log.warning("the spectator's screen is gone; opening it again")
                self.open_spectator()
                missing = -5

    def windows_titled(self, title):
        user32 = ctypes.windll.user32
        found = []
        PROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

        def cb(h, lp):
            if user32.IsWindowVisible(h):
                t = ctypes.create_unicode_buffer(256)
                user32.GetWindowTextW(h, t, 256)
                if t.value == title or t.value.startswith(title + " - "):
                    found.append(h)
            return True
        user32.EnumWindows(PROC(cb), 0)
        return found

    def restart_server_for_update(self):
        """The pilots server on this PC restarts into the update with the console."""
        from urllib.parse import urlparse as up
        url = pilots.server_url(self.s)
        if up(url).hostname in ("127.0.0.1", "localhost"):
            try:
                pilots._post(url + "/api/exit", {"code": 5}, timeout=3)
            except (OSError, ValueError):
                pass

    def start_server(self):
        """The pilots server on this PC ([server] url on 127.0.0.1/localhost,
        as until the centre has its own server): started here, kept running
        by boot.py - unless one already answers."""
        from urllib.parse import urlparse as up
        url = pilots.server_url(self.s)
        if up(url).hostname not in ("127.0.0.1", "localhost"):
            return
        try:
            pilots._get(url + "/api/ping", timeout=2)
            return
        except (OSError, ValueError):
            pass
        boot = os.path.join(conf.PKG, "boot.py")
        subprocess.Popen([sys.executable, boot, "server"], cwd=conf.ROOT, creationflags=0x08000000)
        log.info("the pilots server started on this PC")

    def preload_busy(self):
        """A match starting or running (the preload waits): launching, running, or set up and still preparing."""
        m = self.match
        if not m:
            return False
        return m["status"] in ("launching", "running") or (
            m["status"] == "setup" and getattr(m.get("runner"), "phase", "") in ("preparing", "starting", "connecting", "loading"))

    def run(self):
        threading.Thread(target=self.start_server, name="server-start", daemon=True).start()
        for target in (self.who_loop, self.beacon_loop):
            threading.Thread(target=target, name=target.__name__, daemon=True).start()
        if self.want_browser:
            threading.Thread(target=self.browser_loop, name="browser", daemon=True).start()
            threading.Thread(target=self.spectator_loop, name="spectator", daemon=True).start()
        if self.s.get("preload", "on", "1") != "0":     # the games' consoles into memory (common/preload.py)
            from ..common import preload
            preload.start([conf.find_dir(d) for d in ("game-combined", "game", "launcher", "python")], busy=self.preload_busy)
        threading.Thread(target=games.mw4.warm, args=(True,), name="mw4-warm", daemon=True).start()
        self.serve()


def main():
    Console(windowed="--windowed" in sys.argv, browser="--no-browser" not in sys.argv).run()


if __name__ == "__main__":
    main()
