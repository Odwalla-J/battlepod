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

log = logging.getLogger("console")
HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.join(HERE, "web")

DEFAULTS = {
    "console": {"kiosk": "1", "browser": "", "monitor": "1"},
    "models": {"dir": "", "bt3": "atlas", "firestorm": "mad_cat", "ultimate": "daishi"},
}
EXIT_TO_WINDOWS, EXIT_RESTART = 3, 4
POD_GET = {"status", "inputs", "log"}
POD_POST = {"identify", "test", "service", "config", "app", "power", "reset"}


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
        self.game = self.load_state().get("game")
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
            json.dump({"game": self.game}, f)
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
            proto.call(ip, "/select", {"game": gid})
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
                        "warnings": warn, "errors": h.get("errors", 0), "controllers": h.get("controllers", 0),
                        "screens": h.get("screens", 0)})
        out.sort(key=lambda p: (p["num"] or 99, p["address"]))
        return out

    def snapshot(self):
        return {"version": conf.version(), "game": self.game, "games": GAMES, "pods": self.pod_list(),
                "models": self.models(), "windowed": self.windowed, "seq": self.seq}

    # ------------------------------------------------------------ what the operator does
    def select(self, gid):
        if gid and not game(gid):
            raise ValueError("no such game: %s" % gid)
        self.game = gid or None
        self.save_state()
        log.info("game: %s", self.game)
        self.pushed.clear()
        with self.lock:
            targets = [(ip, p["beacon"]) for ip, p in self.pods.items()]
        for ip, b in targets:
            self.reconcile(ip, b)
        self.bump()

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

    def models(self):
        out = {}
        d = self.models_dir()
        for g in GAMES:
            name = self.s.get("models", g["id"])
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
                if p.startswith("/models/"):
                    name = os.path.basename(p)
                    return self.file(os.path.join(con.models_dir(), name))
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
                    if p.startswith("/api/pod/"):
                        parts = p.split("/")
                        if len(parts) == 5 and parts[4] in POD_POST:
                            ip = con.pod_address(parts[3])
                            out = proto.call(ip, "/" + parts[4], body, timeout=5)
                            con.bump()
                            return self.reply(200, out)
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

    def run(self):
        for target in (self.who_loop, self.beacon_loop):
            threading.Thread(target=target, name=target.__name__, daemon=True).start()
        if self.want_browser:
            threading.Thread(target=self.browser_loop, name="browser", daemon=True).start()
        self.serve()


def main():
    Console(windowed="--windowed" in sys.argv, browser="--no-browser" not in sys.argv).run()


if __name__ == "__main__":
    main()
