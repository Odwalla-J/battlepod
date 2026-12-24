"""TeslaTech on a pod PC.

It owns the pod's screens and follows the console. The pod's state, as the
console moves it through a match (common/proto.py):

    idle        nothing chosen: the pod's number, nothing else
    selected    the console chose a game: its logo, "awaiting match setup"
    setup       the match is set up: this pod's pilot and ride, "stand by"
                (a pod with no pilot keeps showing the logo)
    launching   the game is starting
    ingame      the game has the screens (the pod's windows step aside)
    ended       the match is over: place and score, kept on the plasma sign

Commands (TCP 8895, HTTP, JSON; only from the centre's own network):

    GET  /status            the pod: state, health, settings
    GET  /inputs            every controller, live (for the input test)
    GET  /log?n=200         the end of the pod's log
    GET  /settings          this pod's own settings, and what it has (monitors, serial ports)
    POST /settings          {"values": {section: {key: value}}} - saved; the program restarts to use them
    POST /select            {"game": id or null}
    POST /setup             {"game", "seat": {"pilot", "vehicle", ...} or null, "match": {...}}
    POST /launch            {}
    POST /ingame            {}           (until the games are driven from here)
    POST /end               {"place", "of", "score", ...}
    POST /reset             {}           back to selected (or idle without a game)
    POST /service           {"in": true | false}
    POST /identify          {"seconds": 8}
    POST /test              {"pattern": "bars" | "grid" | "white" | ... | "off", "seconds": 30}
    POST /config            {"number": 1-16, "name": "..."}
    POST /app               {"action": "restart" | "exit"}     (exit: to Windows)
    POST /power             {"action": "restart" | "shutdown"}
    POST /volume            {"volume": 0-100} - this PC's sound (Windows' master volume)
    POST /update            {"url", "version", "sha256"} - fetched, checked, put in (not during a match)

    python -m teslatech.pod.main [--windowed]
"""
import json
import logging
import logging.handlers
import os
import socket
import subprocess
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

from ..common import conf, proto, sysinfo
from ..common.games import game
from .. import games
from . import plasma, render
from .display import Screens

log = logging.getLogger("pod")

DEFAULTS = {
    "pod": {"number": "0", "name": ""},
    "screens": {},                  # monitorN = main | mfd | radar | aux | off (default: by size)
    "mfd": {"tiles": "L:R,L:G,L:B,R:R,R:G"},
    "radar": {"rotate": "0"},
    "plasma": {"port": "auto", "kind": "auto", "baud": "9600", "preview": "0"},
    "controls": {"rio": ""},        # the RIO board's port, COMn, on pods that have one
    "graphics": {"ultimate": "fast"},   # Ultimate's renderer on this pod: fast | shadows | shadows_ao | full | strong (games/mw4.py)
    "dev": {"windowed": "0"},
    "audio": {"volume": ""},        # what the console last set (empty: Windows' own until it does)
}

EXIT_TO_WINDOWS, EXIT_RESTART, EXIT_INSTALL = 3, 4, 5        # what boot.py does with this program's exit code


def setup_logging():
    path = conf.data_path("logs", "pod.log")
    h = logging.handlers.RotatingFileHandler(path, maxBytes=1 << 20, backupCount=3, encoding="utf-8")
    h.setFormatter(logging.Formatter("%(asctime)s %(levelname)s %(name)s: %(message)s"))
    root = logging.getLogger()
    root.setLevel(logging.INFO)
    root.addHandler(h)
    if sys.stderr:
        root.addHandler(logging.StreamHandler())
    return path


class Recent(logging.Handler):
    """The last warnings and errors, for the console's health view."""

    def __init__(self):
        super().__init__(logging.WARNING)
        self.items = []

    def emit(self, r):
        self.items = (self.items + [{"t": int(r.created), "level": r.levelname, "msg": r.getMessage()}])[-30:]


class Pod:
    def __init__(self, windowed=None):
        self.log_path = setup_logging()
        self.recent = Recent()
        logging.getLogger().addHandler(self.recent)
        self.s = conf.Settings("pod.ini", DEFAULTS)
        if windowed is None:
            windowed = self.s.int("dev", "windowed", 0) == 1
        self.windowed = windowed
        self.lock = threading.RLock()
        self.v = {"state": proto.IDLE, "game": None, "seat": None, "match": None, "result": None}
        self.service = True
        self.restore()
        self.identify_until = 0.0
        self.test, self.test_until = None, 0.0
        self.console = None             # (address, port) once a console has asked who is there
        self.changed = threading.Event()
        self.beacon_now = threading.Event()
        self.health = {}
        self.updating = None            # {"version", "step", "error"} while an update comes in
        self.sign = plasma.Sign(self.s)
        self.proc = None                # the game, while this pod runs one
        self.game_ad = None             # its adapter
        self.layout = self.screen_layout()
        self.screens = Screens([dict(l) for l in self.layout], windowed=windowed,
                               on_close=lambda: os._exit(0))
        log.info("TeslaTech pod %s, version %s, %d screen(s)%s", self.num() or "(no number)", conf.version(),
                 len(self.layout), ", windowed" if windowed else "")

    # ------------------------------------------------------------ settings
    def num(self):
        n = self.s.int("pod", "number", 0)
        return n if 1 <= n <= proto.MAX_PODS else 0

    def name(self):
        return self.s.get("pod", "name") or sysinfo.computer_name()

    def screen_layout(self):
        """Each screen: its window, what it shows, and the size it is drawn
        at. Pods: a window over each monitor, its role by [screens] or its
        size. Development: one of each kind, side by side."""
        if self.windowed:
            out = [{"key": "main", "role": "main", "title": "Pod - main screen", "x": 20, "y": 40, "w": 960, "h": 540,
                    "draw": (960, 540), "label": "MAIN SCREEN"},
                   {"key": "mfd", "role": "mfdstrip", "title": "Pod - MFDs 1-5", "x": 1000, "y": 40, "w": 900,
                    "h": 138, "draw": (3296, 480), "label": "MFDS"},
                   {"key": "radar", "role": "radar", "title": "Pod - radar", "x": 1000, "y": 230, "w": 320, "h": 240,
                    "draw": (640, 480), "label": "RADAR"}]
        else:
            out = []
            for m in sysinfo.monitors():
                role = (self.s.get("screens", "monitor%d" % m["n"]) or "").lower()
                if not role:
                    if m["n"] == 1:
                        role = "main"
                    elif (m["w"], m["h"]) == (1280, 480):
                        role = "mfd"
                    elif (m["w"], m["h"]) in ((640, 480), (480, 640), (1024, 768), (768, 1024)):
                        role = "radar"
                    else:
                        role = "aux"
                if role == "off":
                    continue
                draw = {"mfd": (1280, 480), "radar": (640, 480)}.get(role, (m["w"], m["h"]))
                label = {"main": "MAIN SCREEN", "mfd": "MFDS", "radar": "RADAR"}.get(role, "SCREEN %d" % m["n"])
                out.append({"key": "mon%d" % m["n"], "role": role, "title": "TeslaTech", "x": m["x"], "y": m["y"],
                            "w": m["w"], "h": m["h"], "draw": draw, "label": label, "monitor": m["n"]})
        if self.windowed or self.s.int("plasma", "preview", 0):
            out.append({"key": "plasma", "role": "plasma", "title": "Pod - plasma sign", "x": 20, "y": 620,
                        "w": 768, "h": 192, "draw": (768, 192), "label": "PLASMA"})
        return out

    # ------------------------------------------------------------ kept across restarts
    STATE_FILE = "pod-state.json"
    KEEP_FOR = 12 * 3600

    def restore(self):
        """What the pod showed before a restart (if recent), so a pod that
        restarts mid-session comes back as it was. A game that was starting
        or running did not survive: that is "set up" again."""
        try:
            with open(conf.data_path(self.STATE_FILE), encoding="utf-8") as f:
                saved = json.load(f)
        except (OSError, ValueError):
            return
        if time.time() - saved.get("saved", 0) > self.KEEP_FOR:
            return
        v = saved.get("view") or {}
        if v.get("state") in (proto.LAUNCHING, proto.INGAME):
            v["state"] = proto.SETUP
        if v.get("state") in proto.STATES:
            self.v.update({k: v.get(k) for k in self.v})
        self.service = bool(saved.get("service", True))
        log.info("restored: %s, %s", self.v["state"], self.v["game"])

    def save_state(self):
        try:
            tmp = conf.data_path(self.STATE_FILE + ".new")
            with open(tmp, "w", encoding="utf-8") as f:
                json.dump({"saved": time.time(), "view": self.v, "service": self.service}, f)
            os.replace(tmp, conf.data_path(self.STATE_FILE))
        except OSError as e:
            log.warning("could not save the pod's state: %s", e)

    # ------------------------------------------------------------ the view
    def view(self):
        now = time.time()
        with self.lock:
            v = dict(self.v)
            v["num"] = self.num()
            v["service"] = self.service
            v["identify"] = now < self.identify_until
            v["test"] = self.test if now < self.test_until else None
            return v

    def render_loop(self):
        last_timed = False
        while True:
            self.changed.wait(1.0)
            self.changed.clear()
            v = self.view()
            timed = v["identify"] or bool(v["test"])
            # The game has the screens while it runs; a test or identify shows over it.
            if v["state"] == proto.INGAME and not timed and not self.windowed:
                self.screens.hide()
                last_timed = timed
                continue
            if not timed and not last_timed and getattr(self, "_drawn", None) == self._key(v):
                continue
            last_timed = timed
            self._drawn = self._key(v)
            try:
                rot = self.s.int("radar", "rotate", 0)
                tiles = self.s.get("mfd", "tiles", DEFAULTS["mfd"]["tiles"])
                for l in self.layout:
                    w, h = l["draw"]
                    vv = dict(v, label=l["label"])
                    if l["role"] == "main":
                        im = render.main_screen(vv, w, h)
                    elif l["role"] == "mfd":
                        im = render.mfd_screen(vv, w, h, tiles)
                    elif l["role"] == "mfdstrip":
                        im = render.mfd_strip(vv)
                    elif l["role"] == "radar":
                        im = render.radar_screen(vv, w, h, rot if not self.windowed else 0)
                    elif l["role"] == "plasma":
                        im = render.plasma_preview(render.plasma(vv))
                    else:
                        im = render.aux_screen(vv, w, h)
                    self.screens.set(l["key"], im)
                if v["state"] != proto.INGAME and v["state"] != proto.LAUNCHING:
                    self.sign.show(render.plasma(v))
                self.screens.show()
            except Exception:
                log.exception("drawing the screens")

    @staticmethod
    def _key(v):
        return json.dumps(v, sort_keys=True, default=str)

    def set_view(self, **kw):
        with self.lock:
            self.v.update(kw)
            self.save_state()
        log.info("state %s, game %s%s", self.v["state"], self.v["game"],
                 (", pilot %s" % self.v["seat"].get("pilot")) if self.v.get("seat") else "")
        self.changed.set()
        self.beacon_now.set()

    # ------------------------------------------------------------ the game itself
    def game_running(self):
        ad = self.game_ad
        if ad and getattr(ad, "MW4", False):         # (fsrun.exe hands over and is gone)
            return ad.pod_game_running()
        return bool(self.proc and self.proc.poll() is None)

    def start_game(self, run=None):
        """The game of this match, started for the console to drive (the
        pod's seat taken: a pod nobody sits in keeps its splash)."""
        if self.game_running():
            return
        ad = games.adapter(self.v["game"])
        if not ad:
            raise ValueError("%s cannot be launched from TeslaTech yet" % (game(self.v["game"]) or {}).get("name"))
        self.sign.release()             # the game drives the sign now
        if os.environ.get("TESLATECH_SIM_NOGAME"):     # a simulated pod: a stand-in for the game
            log.info("(simulated) the game starts")
            self.game_ad, self.proc = None, subprocess.Popen(
                [sys.executable, "-c", "import time; time.sleep(86400)"], creationflags=0x08000000)
            return
        self.game_ad = ad
        self.started_at = time.time()       # (the preload waits a while: the game is reading its files)
        self.view_node = (run or {}).get("seat")           # (whose view the cockpit shares: /view.mjpg)
        self.proc = ad.pod_start(self.s, self.windowed, run)
        if not getattr(ad, "MW4", False):
            threading.Thread(target=self._watch_game, args=(self.proc,), daemon=True).start()

    def _watch_game(self, proc):
        code = proc.wait()
        log.info("the game stopped (exit %s)", code)
        self.beacon_now.set()

    def stop_game(self):
        p, self.proc = self.proc, None
        ad, self.game_ad = self.game_ad, None
        if ad and getattr(ad, "MW4", False):
            ad.pod_stop()
        if p and p.poll() is None:
            log.info("stopping the game")
            p.terminate()
            try:
                p.wait(10)
            except subprocess.TimeoutExpired:
                p.kill()
        self.sign.reclaim()

    # ------------------------------------------------------------ commands
    def cmd_select(self, b):
        gid = b.get("game")
        if gid and not game(gid):
            raise ValueError("no such game: %s" % gid)
        ad = games.adapter(gid) if gid else None
        if not (getattr(ad, "MW4", False) and self.game_ad is ad and self.game_running()):
            self.stop_game()
        self.set_view(state=proto.SELECTED if gid else proto.IDLE, game=gid or None, seat=None, match=None,
                      result=None)
        # Firestorm or Ultimate chosen: the pod's MW4 starts now, behind the splash, rather than at the setup -
        # its first start after power-on is the longest part of a match's preparation (the console's MW4 waits
        # for it), and the operator seating the pilots meanwhile hides it. The setup keeps it (cmd_setup).
        if getattr(ad, "MW4", False) and self.service and not self.game_running():
            def ahead():            # (on a thread: its first start after power-on outlasts the console's asking)
                try:
                    if self.v["game"] == gid and not self.game_running():
                        self.start_game()
                except (OSError, ValueError) as e:
                    log.info("%s not started ahead: %s", gid, e)
            threading.Thread(target=ahead, name="mw4-ahead", daemon=True).start()

    def cmd_setup(self, b):
        gid = b.get("game") or self.v["game"]
        if not gid or not game(gid):
            raise ValueError("a game first")
        seat = b.get("seat") or None
        if seat is not None and not isinstance(seat, dict):
            raise ValueError("seat: an object or null")
        ad = games.adapter(gid)
        mw4 = getattr(ad, "MW4", False)
        if not (mw4 and seat and self.game_ad is ad and self.game_running()) or b.get("fresh"):
            self.stop_game()
        self.set_view(state=proto.SETUP, game=gid, seat=seat, match=b.get("match"), result=None)
        if mw4 and seat and not self.game_running():
            self.start_game()           # Firestorm's pod side comes up now, behind the splash

    def cmd_launch(self, b):
        if self.v["state"] not in (proto.SETUP, proto.ENDED, proto.LAUNCHING):
            raise ValueError("nothing set up to launch")
        if self.v["seat"]:
            self.start_game(b.get("run"))
        self.set_view(state=proto.LAUNCHING)

    def cmd_ingame(self, b):
        self.set_view(state=proto.INGAME)

    def cmd_end(self, b):
        if not getattr(self.game_ad, "MW4", False):  # Firestorm's pod side runs on, for the next match
            self.stop_game()
        res = {k: b.get(k) for k in ("place", "of", "score") if k in b}
        res.update(b.get("extra") or {})
        self.set_view(state=proto.ENDED, result=res)

    def cmd_reset(self, b):
        self.stop_game()
        self.set_view(state=proto.SELECTED if self.v["game"] else proto.IDLE, seat=None, match=None, result=None)

    def cmd_service(self, b):
        self.service = bool(b.get("in", True))
        self.save_state()
        log.info("in service" if self.service else "out of service")
        self.changed.set()
        self.beacon_now.set()

    def cmd_identify(self, b):
        self.identify_until = time.time() + float(b.get("seconds", 8))
        self.changed.set()
        threading.Timer(float(b.get("seconds", 8)) + 0.2, self.changed.set).start()

    def cmd_test(self, b):
        pat = b.get("pattern", "bars")
        if pat == "off":
            self.test_until = 0
        else:
            secs = float(b.get("seconds", 30))
            self.test, self.test_until = pat, time.time() + secs
            self.identify_until = 0
            threading.Timer(secs + 0.2, self.changed.set).start()
        self.changed.set()

    def cmd_config(self, b):
        if "number" in b:
            n = int(b["number"])
            if not 1 <= n <= proto.MAX_PODS:
                raise ValueError("a pod is number 1 to 4")
            self.s.set("pod", "number", n)
            log.info("pod number set to %d", n)
        if "name" in b:
            self.s.set("pod", "name", str(b["name"])[:40])
        self.changed.set()
        self.beacon_now.set()

    def cmd_app(self, b):
        action = b.get("action")
        code = {"restart": EXIT_RESTART, "exit": EXIT_TO_WINDOWS}.get(action)
        if code is None:
            raise ValueError("restart or exit")
        log.info("asked to %s", action)
        threading.Timer(0.5, lambda: os._exit(code)).start()

    def cmd_power(self, b):
        action = b.get("action")
        flag = {"restart": "/r", "shutdown": "/s"}.get(action)
        if not flag:
            raise ValueError("restart or shutdown")
        log.info("asked to %s the PC", action)
        if os.environ.get("TESLATECH_NO_POWER"):
            return {"message": "not done (TESLATECH_NO_POWER)"}
        subprocess.Popen(["shutdown", flag, "/t", "2"], creationflags=0x08000000)

    def cmd_volume(self, b):
        from ..common import audio
        v = int(b.get("volume"))
        if not 0 <= v <= 100:
            raise ValueError("a volume is 0 to 100")
        if os.environ.get("TESLATECH_NO_AUDIO"):
            log.info("volume %d (not applied: TESLATECH_NO_AUDIO)", v)
        elif not audio.set(v):
            raise ValueError("no sound device on this pod")
        self.s.set("audio", "volume", v)
        log.info("volume %d", v)
        self.beacon_now.set()
        return {"volume": v}

    def volume(self):
        v = self.s.get("audio", "volume")
        return int(v) if v.isdigit() else None

    # ------------------------------------------------------------ this pod's own settings, from the console
    ROLES = ("", "main", "mfd", "radar", "aux", "off")

    def settings_view(self):
        from ..common import sysinfo
        mons = sysinfo.monitors()
        values = {"pod": {"name": self.s.get("pod", "name")},
                  "screens": {"monitor%d" % m["n"]: self.s.get("screens", "monitor%d" % m["n"]) for m in mons},
                  "radar": {"rotate": self.s.get("radar", "rotate", "0")},
                  "mfd": {"tiles": self.s.get("mfd", "tiles", DEFAULTS["mfd"]["tiles"])},
                  "plasma": {k: self.s.get("plasma", k, DEFAULTS["plasma"][k]) for k in ("port", "kind", "baud")},
                  "controls": {"rio": self.s.get("controls", "rio")},
                  "graphics": {"ultimate": self.s.get("graphics", "ultimate", "fast")}}
        return {"values": values, "monitors": [{"n": m["n"], "w": m["w"], "h": m["h"], "primary": m["primary"]} for m in mons],
                "com_ports": sorted(sysinfo.com_ports()), "plasma_boards": sysinfo.usb_ports(*plasma.PLASMA_ID),
                "roles": list(self.ROLES)}

    def cmd_settings(self, b):
        if self.v["state"] in (proto.LAUNCHING, proto.INGAME):
            raise ValueError("not during a match")
        vals = b.get("values") or {}
        import re as _re
        checks = {
            ("pod", "name"): lambda v: len(v) <= 40,
            ("radar", "rotate"): lambda v: v in ("0", "90", "270"),
            ("mfd", "tiles"): lambda v: bool(_re.fullmatch(r"([LR]:[RGBC])(,[LR]:[RGBC]){0,5}", v.replace(" ", ""), _re.I)),
            ("plasma", "port"): lambda v: v.lower() in ("auto", "0") or bool(_re.fullmatch(r"COM\d{1,3}", v, _re.I)),
            ("plasma", "kind"): lambda v: v in ("auto", "bitmap", "rects"),
            ("plasma", "baud"): lambda v: v in ("9600", "19200", "38400", "57600", "115200"),
            ("controls", "rio"): lambda v: v == "" or bool(_re.fullmatch(r"COM\d{1,3}", v, _re.I)),
            ("graphics", "ultimate"): lambda v: v in ("fast", "shadows", "shadows_ao", "full", "strong"),
        }
        changed = []
        for sec, kv in vals.items():
            for k, v in (kv or {}).items():
                v = str(v).strip()
                if sec == "screens":
                    if not _re.fullmatch(r"monitor\d", k) or v not in self.ROLES:
                        raise ValueError("screens: %s = %s?" % (k, v))
                elif (sec, k) not in checks or not checks[(sec, k)](v):
                    raise ValueError("%s %s: %s is not one of its choices" % (sec, k, v or "(empty)"))
                if self.s.get(sec, k) != v:
                    self.s.set(sec, k, v)
                    changed.append("%s.%s" % (sec, k))
        if changed:
            log.info("settings changed from the console: %s; restarting to use them", ", ".join(changed))
            threading.Timer(1.0, lambda: os._exit(EXIT_RESTART)).start()
        return {"changed": changed, "restarting": bool(changed)}

    def cmd_update(self, b):
        from ..common import updates
        url, version, digest = b.get("url"), str(b.get("version") or ""), str(b.get("sha256") or "").lower()
        if not url or not version or len(digest) != 64:
            raise ValueError("url, version and sha256")
        if self.v["state"] in (proto.LAUNCHING, proto.INGAME):
            raise ValueError("not during a match")
        if not updates.newer(version, conf.version()):
            return {"message": "already %s" % conf.version()}
        if self.updating and self.updating.get("step") not in ("failed",):
            return {"message": "already updating"}
        self.updating = {"version": version, "step": "downloading", "error": ""}
        threading.Thread(target=self._update, args=(url, version, digest), name="update", daemon=True).start()
        return {"message": "updating to %s" % version}

    def _update(self, url, version, digest):
        import urllib.request
        from ..common import updates
        path = conf.data_path("updates", "%s%s.zip" % (updates.PREFIX, version))
        try:
            log.info("update %s: downloading %s", version, url)
            with urllib.request.urlopen(url, timeout=30) as r, open(path + ".part", "wb") as f:
                while True:
                    chunk = r.read(1 << 20)
                    if not chunk:
                        break
                    f.write(chunk)
            os.replace(path + ".part", path)
            if updates.sha256(path) != digest:
                raise ValueError("the download does not match the console's copy")
            self.updating["step"] = "installing"
            self.beacon_now.set()
            updates.stage(path)
            log.info("update %s: unpacked; restarting to put it in", version)
            self.stop_game()
            time.sleep(1)
            os._exit(EXIT_INSTALL)
        except Exception as e:
            log.error("update %s failed: %s", version, e)
            self.updating = {"version": version, "step": "failed", "error": str(e)}
            self.beacon_now.set()

    COMMANDS = {"select": "cmd_select", "setup": "cmd_setup", "launch": "cmd_launch", "ingame": "cmd_ingame",
                "end": "cmd_end", "reset": "cmd_reset", "service": "cmd_service", "identify": "cmd_identify",
                "test": "cmd_test", "config": "cmd_config", "app": "cmd_app", "power": "cmd_power",
                "update": "cmd_update", "volume": "cmd_volume", "settings": "cmd_settings"}

    # ------------------------------------------------------------ health
    def check_health(self):
        mons = sysinfo.monitors()
        joys = sysinfo.joysticks()
        ports = sysinfo.com_ports()
        rio = self.s.get("controls", "rio")
        h = {
            "version": conf.version(),
            "uptime": sysinfo.uptime_s(),
            "app_uptime": sysinfo.app_uptime_s(),
            "monitors": [{"n": m["n"], "w": m["w"], "h": m["h"]} for m in mons],
            "screens": [{"key": l["key"], "role": l["role"]} for l in self.layout],
            "controllers": [{"name": j["name"], "ids": j["ids"]} for j in joys],
            "com_ports": sorted(ports),
            "rio": {"port": rio, "present": rio.upper() in ports} if rio else None,
            "plasma": self.sign.status(),
            "disk_free_gb": sysinfo.disk_free_gb(conf.ROOT),
            "errors": len(self.recent.items),
            "game_running": self.game_running(),
        }
        # Problems in a word or two each, for the console's board.
        warn = []
        if not self.num():
            warn.append("no pod number")
        if not joys and not (rio and h["rio"]["present"]):
            warn.append("no controls")
        if rio and not h["rio"]["present"]:
            warn.append("RIO board missing (%s)" % rio)
        if h["plasma"]["error"]:
            warn.append("plasma: " + h["plasma"]["error"])
        if h["disk_free_gb"] is not None and h["disk_free_gb"] < 5:
            warn.append("disk nearly full")
        h["warnings"] = warn
        self.health = h
        return h

    def status(self):
        v = self.view()
        return {"num": v["num"], "name": self.name(), "version": conf.version(), "state": v["state"],
                "game": v["game"], "seat": v["seat"], "match": v["match"], "result": v["result"],
                "service": self.service, "identify": v["identify"], "test": v["test"],
                "console": self.console[0] if self.console else None, "health": self.health or self.check_health()}

    def beacon_msg(self):
        v = self.view()
        h = self.health or {}
        return {"t": "tt-pod", "v": proto.PROTO, "num": v["num"], "name": self.name(), "version": conf.version(),
                "port": proto.POD_PORT, "state": v["state"], "game": v["game"], "service": self.service,
                "pilot": (v["seat"] or {}).get("pilot"), "game_running": self.game_running(),
                "updating": self.updating, "volume": self.volume(),
                "health": {"warnings": h.get("warnings", []), "errors": h.get("errors", 0),
                           "controllers": len(h.get("controllers", [])), "screens": len(self.layout)}}

    # ------------------------------------------------------------ network
    def beacon_loop(self):
        s = proto.udp_socket()
        if SIM_ADDR:
            s.bind((SIM_ADDR, 0))           # (heard from its own address)
        last_health = 0
        while True:
            if time.time() - last_health > 5:
                try:
                    self.check_health()
                except Exception:
                    log.exception("health check")
                last_health = time.time()
            data = proto.pack(self.beacon_msg())
            for to in ([(SIM_CONSOLE, proto.BEACON_PORT)] if SIM_ADDR else
                       [("255.255.255.255", proto.BEACON_PORT)] + ([self.console] if self.console else [])):
                try:
                    s.sendto(data, to)
                except OSError:
                    pass
            self.beacon_now.wait(proto.BEACON_EVERY)
            self.beacon_now.clear()

    def who_loop(self):
        if SIM_ADDR:                        # (a simulated pod knows its console)
            self.console = (SIM_CONSOLE, proto.BEACON_PORT)
            return
        try:
            s = proto.udp_socket(proto.WHO_PORT)
        except OSError as e:
            log.error("cannot listen for the console on UDP %d: %s", proto.WHO_PORT, e)
            return
        while True:
            data, (ip, _) = s.recvfrom(4096)
            m = proto.unpack(data)
            if not m or m.get("t") != "tt-who" or not proto.lan(ip):
                continue
            con = (ip, int(m.get("beacon", proto.BEACON_PORT)))
            if con != self.console:
                log.info("the console is at %s", ip)
                self.console = con
            self.beacon_now.set()

    # ------------------------------------------------------------ the pilot's view
    def view_frame(self, last=0):
        """The cockpit's latest frame (BattleTech 3.0, Red Planet: --share-view) as
        (count, PIL image), or None - nothing shared, or nothing new since `last`."""
        node = getattr(self, "view_node", None)
        if not node or not self.game_running():
            return None
        import mmap
        try:
            m = mmap.mmap(-1, 16 + 480 * 360 * 3, tagname="Local\\battlepod-view-%d" % int(node),
                          access=mmap.ACCESS_READ)
        except (OSError, ValueError):
            return None
        try:
            head = m[:16]
            if head[:4] != b"BPVW":
                return None
            w, h, n = (int.from_bytes(head[k:k + 4], "little") for k in (4, 8, 12))
            if n == last or w * h * 3 + 16 > len(m):
                return None
            from PIL import Image
            return n, Image.frombytes("RGB", (w, h), m[16:16 + w * h * 3])
        finally:
            m.close()

    def serve_view(self, h, stream):
        """GET /view.jpg: the pilot's view now; /view.mjpg: as it goes (multipart JPEG, about 20 a
        second), for the console's spectator screen. 404 when this pod's game shares none."""
        import io
        got = self.view_frame()
        if not got:
            return h.reply(404, {"error": "no view: this pod's game does not share one"})

        def jpeg(img):
            b = io.BytesIO()
            img.save(b, "JPEG", quality=80)
            return b.getvalue()
        if not stream:
            data = jpeg(got[1])
            h.send_response(200)
            h.send_header("Content-Type", "image/jpeg")
            h.send_header("Content-Length", str(len(data)))
            h.send_header("Access-Control-Allow-Origin", "*")
            h.end_headers()
            h.wfile.write(data)
            return
        h.send_response(200)
        h.send_header("Content-Type", "multipart/x-mixed-replace; boundary=frame")
        h.send_header("Cache-Control", "no-store")
        h.send_header("Access-Control-Allow-Origin", "*")
        h.end_headers()
        last, idle = 0, 0
        try:
            while idle < 100:                       # (5 s without a frame: the game has gone)
                got = self.view_frame(last)
                if not got:
                    idle += 1
                    time.sleep(0.05)
                    continue
                idle = 0
                last, img = got
                data = jpeg(img)
                h.wfile.write(b"--frame\r\nContent-Type: image/jpeg\r\nContent-Length: %d\r\n\r\n" % len(data))
                h.wfile.write(data)
                h.wfile.write(b"\r\n")
                time.sleep(0.04)
        except OSError:
            pass                                    # (the viewer went)

    def serve(self):
        pod = self

        class H(BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def reply(self, code, obj):
                body = json.dumps(obj).encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", "application/json")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)

            def allowed(self):
                if proto.lan(self.client_address[0]):
                    return True
                self.reply(403, {"error": "not from the centre's network"})
                return False

            def do_GET(self):
                if not self.allowed():
                    return
                u = urlparse(self.path)
                if u.path == "/status":
                    return self.reply(200, pod.status())
                if u.path == "/record":
                    ad = games.adapter(pod.v["game"])
                    since = float(parse_qs(u.query).get("since", ["0"])[0])
                    rec = ad.record(since) if ad and hasattr(ad, "record") else None
                    return self.reply(200, {"record": rec})
                if u.path == "/settings":
                    return self.reply(200, pod.settings_view())
                if u.path in ("/view.mjpg", "/view.jpg"):
                    return pod.serve_view(self, u.path.endswith(".mjpg"))
                if u.path == "/inputs":
                    return self.reply(200, {"controllers": sysinfo.joysticks()})
                if u.path == "/log":
                    n = int(parse_qs(u.query).get("n", ["200"])[0])
                    try:
                        with open(pod.log_path, encoding="utf-8", errors="replace") as f:
                            lines = f.read().splitlines()[-n:]
                    except OSError:
                        lines = []
                    return self.reply(200, {"lines": lines, "recent": pod.recent.items})
                self.reply(404, {"error": "no such thing"})

            def do_POST(self):
                if not self.allowed():
                    return
                name = urlparse(self.path).path.strip("/")
                fn = pod.COMMANDS.get(name)
                if not fn:
                    return self.reply(404, {"error": "no such command"})
                try:
                    n = int(self.headers.get("Content-Length") or 0)
                    body = json.loads(self.rfile.read(n).decode("utf-8") or "{}") if n else {}
                    out = getattr(pod, fn)(body) or {}
                    self.reply(200, dict({"ok": True, "state": pod.v["state"]}, **out))
                except (ValueError, TypeError) as e:
                    self.reply(400, {"error": str(e)})
                except Exception as e:
                    log.exception("command %s", name)
                    self.reply(500, {"error": str(e)})

        srv = ThreadingHTTPServer((SIM_ADDR or "0.0.0.0", proto.POD_PORT), H)
        log.info("commands on TCP %d", proto.POD_PORT)
        srv.serve_forever()

    def run(self):
        v = self.volume()
        if v is not None and not os.environ.get("TESLATECH_NO_AUDIO"):     # the console's last word, again after a restart
            try:
                from ..common import audio
                audio.set(v)
            except OSError:
                pass
        for target in ((self.beacon_loop, self.who_loop) if os.environ.get("TESLATECH_SIM_HEADLESS")
                       else (self.render_loop, self.beacon_loop, self.who_loop)):
            threading.Thread(target=target, name=target.__name__, daemon=True).start()
        if self.s.get("preload", "on", "1") != "0" and not SIM_ADDR:     # the games' files into memory (common/preload.py)
            from ..common import preload
            preload.start([conf.find_dir(d) for d in ("game-combined", "game", "redplanet", "battletech", "rp4", "python")],
                          busy=lambda: self.v["state"] in (proto.SETUP, proto.LAUNCHING, proto.INGAME)
                          or time.time() - getattr(self, "started_at", 0) < 30)    # (not game_running: MW4 runs on between matches)
        if not SIM_ADDR:            # what the first Firestorm or Ultimate setup would wait for, done now
            threading.Thread(target=games.mw4.warm, name="mw4-warm", daemon=True).start()
        self.changed.set()
        self.serve()


# Several pods on one PC, for testing the console with a full house (tools/simpods.py):
# TESLATECH_SIM_ADDR binds this pod to its own loopback address (127.0.0.2 ...) and sends its
# beacons to TESLATECH_SIM_CONSOLE; TESLATECH_SIM_HEADLESS draws no screens; TESLATECH_SIM_NOGAME
# starts a stand-in instead of the game. None of them is set on a real pod.
SIM_ADDR = os.environ.get("TESLATECH_SIM_ADDR", "")
SIM_CONSOLE = os.environ.get("TESLATECH_SIM_CONSOLE", "127.0.0.1")


def main():
    windowed = True if "--windowed" in sys.argv else None
    try:
        Pod(windowed).run()
    except OSError as e:
        log.error("could not start: %s", e)
        raise


if __name__ == "__main__":
    main()
