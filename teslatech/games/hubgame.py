"""The two games that run on battlepod's own emulator - BattleTech 3.0 and
Red Planet (VWE release 13.1.8) - as TeslaTech runs them.

A match is battlepod's tools/hub.py, on the console: the network between
the pods, the game's start, CPU pilots (each a whole emulated pod, no
window), and a state file of the match as it goes (--state). Each seated
pod runs its cockpit (cockpit.exe: the pod's 68020 running its own
firmware) joined to the hub as a seat (--net HOST:PORT --net-node N); the
hub, with --end-remote, ends their cockpits with the match.

Where things are: the packaged game beside teslatech\\ - battletech\\ or
redplanet\\: cockpit.exe, battlepod.exe, tools\\hub.py, Game Files\\, the
cockpit's settings (battletech.ini / redplanet.ini), logs\\.
"""
import importlib.util
import json
import logging
import os
import re
import subprocess
import sys
import threading
import time

from ..common import conf

log = logging.getLogger("hubgame")
NO_WINDOW = 0x08000000 | 0x00000200          # CREATE_NO_WINDOW | CREATE_NEW_PROCESS_GROUP


class HubGame:
    GAME_ID = ""
    POD_VIEW = True         # the pods' cockpits share the pilot's view (--share-view, the pod's /view.mjpg)
    FOLDER = ""             # battletech | redplanet
    INI = ""                # the cockpit's settings file there
    PORT = 0
    BOT_NAMES = []
    NAME_LEN = 8            # the pod's name plate

    # ------------------------------------------------------------ the release
    @classmethod
    def home(cls):
        return conf.find_dir(cls.FOLDER)

    @classmethod
    def game_files(cls):
        """The release's Game Files: the folder the cockpit's settings name
        ([game] files), else the one packaged beside it."""
        ini = os.path.join(cls.home(), cls.INI)
        named = ""
        try:
            with open(ini, encoding="latin-1") as f:
                sec = ""
                for l in f:
                    t = l.strip()
                    if t.startswith("["):
                        sec = t.strip("[]").lower()
                    elif sec == "game" and t.lower().startswith("files="):
                        named = t.split("=", 1)[1].strip()
        except OSError:
            pass
        for p in (named, os.path.join(cls.home(), "Game Files")):
            if p and os.path.isfile(os.path.join(p, "Full_Load_3_0")):
                return p
        return os.path.join(cls.home(), "Game Files")

    @staticmethod
    def read_list(path):
        try:
            text = open(path, "rb").read().decode("mac-roman", "replace")
        except OSError:
            return []
        return [l for l in text.replace("\r", "\n").split("\n")]

    @classmethod
    def hub_module(cls):
        """The game's hub.py, for what the pods are started with (POD_ARGS)."""
        path = os.path.join(cls.home(), "tools", "hub.py")
        spec = importlib.util.spec_from_file_location("hub_" + cls.FOLDER, path)
        mod = importlib.util.module_from_spec(spec)
        sys.path.insert(0, os.path.dirname(path))
        try:
            spec.loader.exec_module(mod)
        finally:
            sys.path.remove(os.path.dirname(path))
        return mod

    @classmethod
    def clean_name(cls, n):
        return re.sub(r"[^ -~]", "", n or "").replace(",", "")[:cls.NAME_LEN] or "Pilot"

    # what each game adds to the hub's command line and environment
    @classmethod
    def hub_args(cls, settings, seats, bots):
        return [], {}

    @classmethod
    def pod_extra_args(cls):
        return []

    @classmethod
    def standings(cls, state, seats):
        raise NotImplementedError

    # ------------------------------------------------------------ the pod's side
    @classmethod
    def pod_start(cls, pod_settings, windowed, run=None):
        """This pod's cockpit, joined to the console's hub as its seat."""
        run = run or {}
        home, gf = cls.home(), cls.game_files()
        exe = os.path.join(home, "cockpit.exe")
        if not os.path.isfile(exe):
            raise ValueError("%s is not on this pod (%s)" % (cls.FOLDER, exe))
        if not run.get("host") or not run.get("seat"):
            raise ValueError("the console's hub and this pod's seat were not given")
        hub = cls.hub_module()
        argv = [exe, os.path.join(gf, "Full_Load_3_0")] + list(hub.POD_ARGS) + [
            "--net", "%s:%d" % (run["host"], int(run.get("port") or cls.PORT)),
            "--net-node", str(int(run["seat"])), "--live-pod",
            "--share-view"] + cls.pod_extra_args()        # (the pilot's view, for the spectator's screen)
        env = dict(os.environ, BATTLEPOD_INI=os.path.join(home, cls.INI))
        # The radar as the pod's setting has it: 90, the monitor on its side as
        # in the pods (Windows landscape) - the cockpit turns its page as
        # Firestorm and Red Planet 4 draw theirs, a quarter turn counter-
        # clockwise (its [radar] rotate = 270); 270 the other way; 0 landscape.
        prot = pod_settings.int("radar", "rotate", 0) if pod_settings else 0
        conf.set_ini(os.path.join(home, cls.INI), "radar", "rotate", {90: "270", 270: "90"}.get(prot, "0"))
        os.makedirs(os.path.join(home, "logs"), exist_ok=True)
        out = open(os.path.join(home, "logs", "join.log"), "w")
        log.info("joining the hub at %s:%s as seat %s", run["host"], run.get("port") or cls.PORT, run["seat"])
        try:
            return subprocess.Popen(argv, cwd=home, env=env, stdout=out, stderr=subprocess.STDOUT,
                                    stdin=subprocess.DEVNULL, creationflags=NO_WINDOW)
        finally:
            out.close()


class HubMatch:
    """One match, run by the hub on the console. seats: [{"pod", "address",
    "pilot", ...}] in the order they get the hub's remote seats (1, 2...)."""

    def __init__(self, game_cls, settings, seats, on_change=None):
        from ..common import proto
        self.g = game_cls
        self.settings = settings
        self.seats = seats
        self.length = int(float(settings.get("minutes") or 0) * 60)
        self.on_change = on_change or (lambda: None)
        self.phase = "starting"
        self.error = None
        self.proc = None
        self.state_now = {}
        self.live_at = None
        self.stop_flag = False
        self.log_lines = []
        self.host = proto.own_ip()
        self.state_path = conf.data_path("matches", "%s-state.json" % game_cls.GAME_ID)
        self.bots = max(0, min(8 - len(seats), int(settings.get("bots") or 0)))

    def _log(self, msg):
        log.info(msg)
        self.log_lines = (self.log_lines + [time.strftime("%H:%M:%S ") + msg])[-60:]
        self.on_change()

    def pod_run(self, seat):
        """What a pod is told at launch: where the hub is, and its seat."""
        return {"host": self.host, "port": self.g.PORT, "seat": self.seats.index(seat) + 1}

    def start(self):
        g = self.g
        home = g.home()
        try:
            os.remove(self.state_path)
        except OSError:
            pass
        extra, env_extra = g.hub_args(self.settings, self.seats, self.bots)
        names = [g.clean_name(s["pilot"]) for s in self.seats] + g.BOT_NAMES[:self.bots]
        argv = [sys.executable, os.path.join(home, "tools", "hub.py"), "--bots", str(self.bots),
                "--remote", str(len(self.seats)), "--listen", "0.0.0.0", "--port", str(g.PORT), "--end-remote",
                "--names", ",".join(names), "--state", self.state_path, "--bin", home,
                "--logs", os.path.join(home, "logs")] + extra
        env = dict(os.environ, VWE_GAME_FILES=g.game_files(), BATTLEPOD_INI=os.path.join(home, g.INI),
                   PYTHONUNBUFFERED="1", **env_extra)
        os.makedirs(os.path.join(home, "logs"), exist_ok=True)
        out = open(os.path.join(home, "logs", "hub.log"), "w")
        self.proc = subprocess.Popen(argv, cwd=home, env=env, stdout=out, stderr=subprocess.STDOUT,
                                     stdin=subprocess.DEVNULL, creationflags=NO_WINDOW)
        out.close()
        try:                                # (for a console started again: stop_left_hub)
            with open(conf.data_path("hub.pid"), "w") as f:
                f.write(str(self.proc.pid))
        except OSError:
            pass
        self._log("the hub is up on port %d: %s, %d CPU pilot%s" % (
            g.PORT, ", ".join(names[:len(self.seats)]), self.bots, "" if self.bots == 1 else "s"))
        self.phase = "connecting"
        threading.Thread(target=self._follow, name="hub-follow", daemon=True).start()

    def _follow(self):
        last_t = None
        while True:
            time.sleep(0.5)
            st = None
            try:
                with open(self.state_path, encoding="utf-8") as f:
                    st = json.load(f)
            except (OSError, ValueError):
                pass
            if st:
                self.state_now = st
                pods = st.get("pods") or []
                remote = [p for p in pods if p.get("remote")]
                if self.phase == "connecting" and remote and all(p.get("joined") for p in remote):
                    self.phase = "loading"
                    self._log("every pod has joined")
                if self.phase in ("connecting", "loading") and any(p.get("live") for p in remote):
                    self.phase = "running"
                    self.live_at = st.get("t", 0)
                    self._log("the match is on")
                if st.get("t") != last_t:
                    last_t = st.get("t")
                    self.on_change()
                if st.get("over"):
                    self._log("the hub says the match is over")
                    break
            if self.proc.poll() is not None:
                if not st or not st.get("over"):
                    if not self.stop_flag:
                        self.error = "the hub stopped (exit %s) - see %s" % (
                            self.proc.returncode, os.path.join(self.g.home(), "logs", "hub.log"))
                break
        if self.proc.poll() is None:
            try:
                self.proc.wait(15)
            except subprocess.TimeoutExpired:
                self.proc.kill()
        self.phase = "ended"
        self.on_change()

    def end(self):
        try:
            os.remove(conf.data_path("hub.pid"))
        except OSError:
            pass
        self._log("ended by the operator")
        self.stop_flag = True
        if self.proc and self.proc.poll() is None:
            # the hub and what it started - the CPU pilots' pods - all of it
            subprocess.run(["taskkill", "/T", "/F", "/PID", str(self.proc.pid)], capture_output=True,
                           creationflags=0x08000000)

    def standings(self):
        return self.g.standings(self.state_now, self.seats)

    def positions(self):
        """Every vehicle on the map now: [{"pod", "name", "x", "y", "heading", "live", "down"}]."""
        out = []
        for p in self.state_now.get("pods") or []:
            seat = self.seats[p["node"] - 1] if p.get("remote") and 1 <= p.get("node", 0) <= len(self.seats) else None
            if p.get("x") is None:
                continue
            out.append({"pod": seat["pod"] if seat else None, "name": seat["pilot"] if seat else p.get("name"),
                        "x": p["x"], "y": p["y"], "heading": p.get("heading") or 0, "live": bool(p.get("live")),
                        "down": bool(p.get("down"))})
        return out

    def map_data(self):
        st = self.state_now
        return {"bounds": st.get("bounds"), "objects": st.get("map") or [], "scenario": st.get("scenario")}

    def remaining(self):
        if self.phase != "running":
            return None
        if self.state_now.get("left") is not None:          # Red Planet's own clock
            return max(0, int(self.state_now["left"]))
        if not self.length or self.live_at is None:
            return None
        return max(0, int(self.length - (self.state_now.get("t", 0) - self.live_at)))

    def state(self):
        return {"phase": self.phase, "length": self.length, "remaining": self.remaining(),
                "standings": self.standings(), "error": self.error, "log": self.log_lines[-12:],
                "positions": self.positions() if self.phase == "running" else []}


def stop_left_hub():
    """A hub this console started and lost - the console stopped or restarted
    mid-match - still holds the game's port, and the next match's hub could
    not start. Its process id was kept (hub.pid in data): stopped, with its CPU
    pilots, if that process is still a hub. (Not any hub: the launcher's own
    BattleTech 3.0 page uses the same port.)"""
    path = conf.data_path("hub.pid")
    try:
        with open(path) as f:
            pid = int(f.read().strip())
    except (OSError, ValueError):
        return False
    try:
        os.remove(path)
    except OSError:
        pass
    ps = "(Get-CimInstance Win32_Process -Filter \"ProcessId=%d\").CommandLine" % pid
    try:
        cmd = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True,
                             timeout=20, creationflags=NO_WINDOW).stdout
    except (OSError, subprocess.SubprocessError):
        return False
    if "hub.py" not in cmd:
        return False
    subprocess.run(["taskkill", "/T", "/F", "/PID", str(pid)], capture_output=True, creationflags=NO_WINDOW)
    log.info("stopped the hub left from before (pid %d)", pid)
    return True
