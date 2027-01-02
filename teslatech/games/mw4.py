"""BattleTech: Firestorm and BattleTech: Ultimate (MechWarrior 4 on the pods,
with the Firestorm shim) in TeslaTech.

The game's own console - MW4.exe in its console role (ctcl1) - still runs
the match: it is started on the console PC, hidden off-screen, and driven
through its own natives on its control port (the shim's conapi, UDP 9101),
by the launcher's console.py, never by clicks. The operator only ever sees
TeslaTech.

    send setup  the seated pods start Firestorm's pod side (Launcher.exe,
                which starts the pod's MW4) behind their splash; the console
                lists them for the game ([teslas] in ctcl.ini: "PodN") and
                starts its MW4 console; the match is ready to launch once
                every seated pod is linked to it and waiting
    launch      the match set up on the console - mode, map, options, a
                line per pilot (and bots) - loaded and launched
    the match   the scoreboard from a seated pod's match record (the .pr
                its MW4 writes as the match goes - the battle report's), and
                its end from the console (no pod still in the mission)

Firestorm runs from game\\, Ultimate from game-combined\\ (the editions'
own folders, settings and shims). The launcher's code (launcher\\) does the
console's work: console.py, career.py (the records), fslauncher's 'Mech
table and [teslas] handling.
"""
import ctypes
import glob
import logging
import os
import re
import subprocess
import sys
import threading
import time
from ctypes import wintypes

from ..common import conf

log = logging.getLogger("mw4")
NO_WINDOW = 0x08000000
FOLDERS = {"firestorm": "game", "ultimate": "game-combined"}
TIMES = [3, 5, 8, 10, 15, 20, 30]
PREP_LOCK = threading.Lock()        # one preparation at a time starts the game's console
MAX_BOTS = 8                        # bots the setup seats, each with a skill and a 'Mech of its own
RADAR = 56                          # the radar option's parameter (the launcher's console.py, OPTIONS)
RADAR_OWN = {}                      # edition -> the console's own radar setting, before any match changed it


def launcher_module(name):
    """A module of the launcher's (launcher\\), imported once."""
    d = conf.find_dir("launcher")
    if d not in sys.path:
        sys.path.insert(0, d)
    return __import__(name)


def folder(edition):
    return conf.find_dir(FOLDERS[edition])


def mech_table(edition):
    return launcher_module("fslauncher").mech_table(folder(edition))


def pod_name(num):
    return "Pod%d" % num


# ------------------------------------------------------------ the catalogue
def schema_for(edition):
    con = launcher_module("console")
    game = folder(edition)
    mp = con.maps(game)
    modes = [(str(rs), name, None, [], desc) for rs, name, desc, team in con.MODES
             if any(rs in m["modes"] for m in mp)]
    maps = [(m["file"], m["name"], "/art/mw4/maps/%s.png" % m["file"], [str(r) for r in m["modes"]]) for m in mp]
    table = mech_table(edition)
    mechs = [(str(i), v or c) for i, (c, v) in enumerate(table)]
    stock = next((str(i) for i, (c, v) in enumerate(table) if c == "Mad Cat" and not v), "0")
    return {
        "settings": [
            {"key": "mode", "label": "Game type", "type": "choice", "default": "15" if any(m[0] == "15" for m in modes) else
             (modes[0][0] if modes else "15"), "options": [(m[0], m[1]) for m in modes],
             "help": {m[0]: m[4] for m in modes}, "teams": [str(m[0]) for m in con.MODES if m[3]]},
            {"key": "map", "label": "Map", "type": "choice", "default": maps[0][0] if maps else "",
             "options": maps, "filter_by": "mode"},
            {"key": "time_limit", "label": "Time limit", "type": "choice", "default": "10",
             "options": [(str(t), "%d minutes" % t) for t in TIMES]},
            {"key": "night", "label": "Time of day", "type": "choice", "default": "0",
             "options": [("0", "Day"), ("1", "Night")]},
            {"key": "visibility", "label": "Visibility", "type": "choice", "default": "0",
             "options": [("0", "As the map has it"), ("1", "Clear"), ("2", "Light fog"), ("3", "Heavy fog"),
                         ("4", "Pea soup")]},
            {"key": "weather", "label": "Weather", "type": "choice", "default": "0",
             "options": [("0", "Off"), ("1", "On")]},
            {"key": "radar", "label": "Radar", "type": "choice", "default": "",
             "options": [("", "The game's own"), ("0", "Novice"), ("1", "Normal"), ("2", "Team only"), ("3", "No radar")]},
            # (as the game's own console starts: its options.ini)
            {"key": "heat", "label": "Heat", "type": "toggle", "default": "1"},
            {"key": "friendly_fire", "label": "Friendly fire", "type": "toggle", "default": "1"},
            {"key": "splash", "label": "Splash damage", "type": "toggle", "default": "0"},
            {"key": "limited_ammo", "label": "Limited ammo", "type": "toggle", "default": "1"},
        ],
        # The bots: a line each, with these to choose.
        "bots": {"max": MAX_BOTS, "default_skill": "3", "skills": [(str(k), n) for k, n in con.BOTS]},
        "seat": [
            {"key": "vehicle", "label": "'Mech", "type": "choice", "default": stock, "options": mechs},
            {"key": "camo", "label": "Skin", "type": "choice", "default": "1",
             "options": [(str(n), "Skin %d" % n) for n in range(1, 17)]},
            {"key": "unit", "label": "Decal", "type": "choice", "default": "1",
             "options": [(str(n), "Decal %d" % n) for n in range(1, 18)]},
            {"key": "team", "label": "Team", "type": "choice", "default": "0",
             "options": [(str(i), t) for i, t in enumerate(con.TEAMS[:8])]},
        ],
        "seat_defaults": [{"team": t, "camo": c} for t, c in (("0", "1"), ("1", "2"), ("0", "3"), ("1", "4"))],
        "scoreboard": {"score": "Score", "kills": "Kills", "deaths": "Deaths"},
        "name_len": 15,
    }


def describe_seat_for(edition, seat):
    table = mech_table(edition)
    try:
        c, v = table[int(seat.get("vehicle"))]
    except (ValueError, IndexError, TypeError):
        c, v = seat.get("vehicle"), ""
    return {"vehicle": v or c, "colour": "Skin %s" % seat.get("camo", "1"), "badge": ""}


# ------------------------------------------------------------ the console's MW4
def console_procs():
    return [p for p in launcher_module("fslauncher").processes(fresh=True) if p["role"] in ("console",)]


# The spectator camera: Firestorm's own camera ship - MW4 run as -ctcltype 3 at a station of the
# centre, added to the match as a player with no 'Mech (CTCL_AddPlayer names it "Camera Ship"); it
# follows the battle and shows the pilot it watches, the scoreboard and the clock. The centre's
# originals put it on a PC of its own; here it is a station on the console PC at a loopback address
# (the game refuses 127.0.0.1 and the PC's own), its launcher starting [Games] 1 - the camera.
CAMERA_ADDRESS, CAMERA_NAME = "127.0.0.2", "Cameraship"


def camera_on(seats):
    """[spectator] camera = 1 in the console's settings - and no seated pod on
    this PC (a PC has one station: its launcher holds the station's port)."""
    if conf.Settings("console.ini").get("spectator", "camera", "0").strip() != "1":
        return False
    fsl = launcher_module("fslauncher")
    return not any(fsl.on_this_pc(s["address"]) for s in seats)


def start_console(edition, seats, say=log.info):
    """The game's console - MW4 as ctcl1, hidden - started for these seats (pod numbers and addresses),
    with the report printer and the camera's station; started again if the pods it lists changed, left as it
    is if it runs for them already. Under PREP_LOCK. The camera (on or off) returned."""
    camera = camera_on(seats)
    changed = write_teslas(edition, seats, camera)
    running = launcher_module("fslauncher").processes(fresh=True)    # (once: each asking starts PowerShell)
    procs = [p for p in running if p["role"] in ("console",)]
    if procs and changed:
        say("the pods changed: the console starts again")
        subprocess.run(["taskkill", "/F"] + sum([["/PID", str(p["pid"])] for p in procs], []),
                       capture_output=True, creationflags=NO_WINDOW)
        time.sleep(2)
        procs = []
    if not procs:
        game = folder(edition)
        shim = launcher_module("fslauncher").Ini(os.path.join(game, "shim.ini"))
        shim.set("profiles", "fill_console", "0")      # TeslaTech seats the pilots, not the shim's clicks
        # The game's console runs hidden: nothing of its own drawing is seen, so no Direct3D 11 device
        # for it - on the console PC (R5 240) making that device and its shaders was ~10 s of its
        # first start after power-on, of the ~26 s the pods wait for it (24 December 2026).
        shim.set("d3d11.ctcl1", "enable", "0")
        if camera:
            shim.set("rio.ctcl3", "control_port", "9102")     # (the console's is 9101)
            mon = spectator_monitor()
            if mon:
                shim.set("main.ctcl3", "fullscreen", "1")
                shim.set("main.ctcl3", "monitor", str(mon["n"]))
        shim.save()
        if not any(p["role"] == "report printer" for p in running):
            # VWE's report printer: the pods write their match records (the scoreboard) for it
            pr = subprocess.STARTUPINFO()
            pr.dwFlags |= subprocess.STARTF_USESHOWWINDOW
            pr.wShowWindow = 7          # SW_SHOWMINNOACTIVE
            subprocess.Popen([os.path.join(game, "fsrun.exe"), "-exe", "mw4print.exe"], cwd=game,
                             startupinfo=pr, creationflags=NO_WINDOW)
        if camera and not any(p["role"] == "pod launcher" for p in running):
            say("starting the spectator camera's station")
            subprocess.Popen([os.path.join(game, "fsrun.exe"), "-exe", "Launcher.exe"], cwd=game,
                             creationflags=NO_WINDOW)
            time.sleep(4)
        say("starting the game's console")
        si = subprocess.STARTUPINFO()
        si.dwFlags |= subprocess.STARTF_USESHOWWINDOW
        si.wShowWindow = 4          # SW_SHOWNOACTIVATE: never taking the kiosk's front
        subprocess.Popen([os.path.join(game, "fsrun.exe"), "-ctcltype", "1", "/gosnoblade"], cwd=game,
                         startupinfo=si, creationflags=NO_WINDOW)
        time.sleep(5)           # its process up before another preparation looks for it
    return camera


def write_teslas(edition, seats, camera=False):
    """[teslas] in the edition's ctcl.ini: the seated pods, in pod order,
    named PodN; this PC's own pod (a one-PC centre) as the launcher lists it;
    the camera's station, marked *, when there is one - and this PC's
    launcher then starting the camera. True if it changed."""
    fsl = launcher_module("fslauncher")
    path = os.path.join(folder(edition), "ctcl.ini")
    ctcl = fsl.Ini(path)
    before = list(ctcl.lines)
    pairs = [(s["address"], "%s, %s" % (pod_name(s["pod"]), s["address"])) for s in seats]
    if camera:
        pairs.append(("*" + CAMERA_ADDRESS, "%s, %s" % (CAMERA_NAME, CAMERA_ADDRESS)))
    ctcl.replace_section("teslas", pairs)
    both = any(fsl.on_this_pc(s["address"]) for s in seats)
    fsl.heal_teslas(ctcl, both)
    game_cmd = ctcl.get("Games", "1", "")
    fsrun = os.path.join(folder(edition), "fsrun.exe")
    if camera and "-ctcltype 3" not in game_cmd:
        ctcl.set("Games", "1", "%s -ctcltype 3 /gosnoblade" % fsrun)
    elif not camera and both and "-ctcltype 3" in game_cmd:      # (this PC a pod again: its own game)
        ctcl.set("Games", "1", "%s -mechview 1 -tmfds 1 -3dt -ctcltype 2 /gosnoblade" % fsrun)
    if ctcl.lines != before:
        ctcl.save()
        return True
    return False


def move_to_monitor(pid, mon):
    """A game window over a monitor ({x, y, w, h}) - the camera's, on the spectator's screen."""
    user32 = ctypes.windll.user32
    found = []
    PROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def cb(h, lp):
        p = wintypes.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h):
            found.append(h)
        return True
    user32.EnumWindows(PROC(cb), 0)
    user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND] + [ctypes.c_int] * 4 + [wintypes.UINT]
    for h in found:
        user32.SetWindowPos(h, wintypes.HWND(0), mon["x"], mon["y"], mon["w"], mon["h"], 0x0010 | 0x0040)
    return bool(found)


def camera_pids():
    """The camera's MW4 (-ctcltype 3) on this PC."""
    ps = ("Get-CimInstance Win32_Process -Filter \"Name='MW4.exe'\" | Where-Object { "
          "$_.CommandLine -like '*-ctcltype 3*' } | ForEach-Object { $_.ProcessId }")
    out = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True,
                         creationflags=NO_WINDOW).stdout
    return [int(x) for x in out.split() if x.isdigit()]


def spectator_monitor():
    from ..common import sysinfo
    n = conf.Settings("console.ini").int("console", "spectator_monitor", 2)
    return next((m for m in sysinfo.monitors() if m["n"] == n and n > 1), None)


def move_off_screen(pid):
    """The console's MW4 window out of the kiosk's way - moved, not
    minimised: minimised, it stops drawing its frames, and its control
    port is answered from its frame."""
    user32 = ctypes.windll.user32
    found = []
    PROC = ctypes.WINFUNCTYPE(wintypes.BOOL, wintypes.HWND, wintypes.LPARAM)

    def cb(h, lp):
        p = wintypes.DWORD()
        user32.GetWindowThreadProcessId(h, ctypes.byref(p))
        if p.value == pid and user32.IsWindowVisible(h):
            found.append(h)
        return True
    user32.EnumWindows(PROC(cb), 0)
    user32.SetWindowPos.argtypes = [wintypes.HWND, wintypes.HWND] + [ctypes.c_int] * 4 + [wintypes.UINT]
    for h in found:
        user32.SetWindowPos(h, None, -4000, -4000, 0, 0, 0x0001 | 0x0004 | 0x0010)     # NOSIZE NOZORDER NOACTIVATE
    return bool(found)


class MW4Match:
    """A Firestorm or Ultimate match, from send setup to its end."""

    def __init__(self, edition, settings, seats, on_change=None):
        self.edition = edition
        self.settings = settings
        self.seats = seats              # [{"pod", "address", "pilot", "vehicle", "camo", "unit", "team"}]
        self.on_change = on_change or (lambda: None)
        self.phase = "preparing"
        self.error = None
        self.log_lines = []
        self.length = int(settings.get("time_limit") or 10) * 60
        self.started = None
        self.launched_at = None
        self.board = []
        self.stop_flag = False
        self.stopped_at = None
        con = launcher_module("console")
        self.con = con.Console(folder(edition), lambda: mech_table(edition))

    def _log(self, msg):
        log.info(msg)
        self.log_lines = (self.log_lines + [time.strftime("%H:%M:%S ") + msg])[-60:]
        self.on_change()

    # ---- getting ready (at send setup)
    def prepare(self, pod_ready, fresh=False):
        """In the background: the console's MW4 started for these pods (anew
        if the pods it lists changed) once the pods' own are up. pod_ready(seat)
        says whether a pod's MW4 is running."""
        threading.Thread(target=self._prepare, args=(pod_ready, fresh), name="mw4-prepare", daemon=True).start()

    def _prepare(self, pod_ready, fresh=False):
        try:
            self._log("the pods start %s%s" % ("Ultimate" if self.edition == "ultimate" else "Firestorm",
                                               " afresh" if fresh else ""))
            if fresh:
                time.sleep(8)           # the old one gone before "running" is believed
            until = time.time() + 90
            while time.time() < until and not all(pod_ready(s) for s in self.seats):
                time.sleep(1)
            if self.stop_flag:
                return
            if not all(pod_ready(s) for s in self.seats):
                raise RuntimeError("pod %s did not start the game" % ", ".join(
                    str(s["pod"]) for s in self.seats if not pod_ready(s)))
            time.sleep(3)               # their MW4 listening
            PREP_LOCK.acquire()
            try:
                if self.stop_flag:      # a newer setup took over
                    return
                self._start_console()
            finally:
                PREP_LOCK.release()
            until = time.time() + 120
            while time.time() < until and not self.stop_flag:
                for p in console_procs():
                    move_off_screen(p["pid"])
                if self.linked():
                    self.phase = "ready"
                    self._log("every pod is linked to the console")
                    return
                time.sleep(1.5)
            if self.stop_flag:
                return
            raise RuntimeError("the pods did not link to the game's console")
        except Exception as e:
            self.error = str(e)
            self.phase = "failed"
            self._log("not ready: %s" % e)

    def _start_console(self):
        self.camera = start_console(self.edition, self.seats, self._log)

    def console_pods(self):
        try:
            return {p.get("name", "").split(",")[0].strip(): p for p in self.con.link.state().get("pod", [])}
        except Exception:
            return {}

    def linked(self):
        pods = self.console_pods()
        return all((pods.get(pod_name(s["pod"])) or {}).get("launcher") == 1 and
                   pods[pod_name(s["pod"])].get("game_link") == 1 and
                   pods[pod_name(s["pod"])].get("game_state") == 1 for s in self.seats)

    def flag(self, key):
        return 1 if self.settings.get(key) == "1" else 0

    def radar(self):
        """The radar option to set: the one chosen, or the console's own again - it keeps an option from
        match to match, so its own is read before the first match sets another."""
        if self.edition not in RADAR_OWN:
            try:
                RADAR_OWN[self.edition] = int(self.con.link.state()["param"][str(RADAR)])
            except Exception as e:
                self._log("the radar option could not be read: %s" % e)
        v = self.settings.get("radar") or ""
        return int(v) if v else RADAR_OWN.get(self.edition)

    # ---- the match
    def pod_run(self, seat):
        return {}

    def clear_assignments(self):
        """The Firestorm shim on this console puts a pilot assigned to a pod
        (profiles\assign.ini, from the launcher's sign-in) into that pod's
        slot, whatever the slot says. TeslaTech seats every pilot itself:
        those for the pods it seats are taken out."""
        fsl = launcher_module("fslauncher")
        path = os.path.join(folder(self.edition), "profiles", "assign.ini")
        if not os.path.exists(path):
            return
        ini = fsl.Ini(path)
        ctcl = fsl.Ini(os.path.join(folder(self.edition), "ctcl.ini"))
        ips = {ip for ip, v in ctcl.items("teslas")}
        cut = [ip for ip in ips if ini._find(ip)]
        if not cut:
            return
        for ip in cut:
            r = ini._find(ip)
            del ini.lines[r[0]:r[1]]
        ini.save()
        self._log("seats taken over from the launcher's sign-ins: %s" % ", ".join(sorted(cut)))

    def start(self):
        if self.phase != "ready":
            raise ValueError("the pods are not ready yet: %s" % (self.error or "still starting"))
        self.clear_assignments()
        pods = self.console_pods()
        idx = {n: p["i"] for n, p in pods.items()}
        lines = [{"kind": "pod", "pod": idx[pod_name(s["pod"])], "pilot": s["pilot"], "mech": int(s["vehicle"]),
                  "camo": int(s.get("camo") or 1), "unit": int(s.get("unit") or 1), "team": int(s.get("team") or 0)}
                 for s in self.seats]
        for k, b in enumerate(self.settings.get("bots") or []):
            lines.append({"kind": "bot", "skill": int(b.get("skill") or 3), "mech": b.get("vehicle") or "random",
                          "team": int(b.get("team") or 0)})
        cam = pods.get(CAMERA_NAME) if getattr(self, "camera", False) else None
        if cam and cam.get("launcher") == 1 and cam.get("game_link") == 1 and cam.get("game_state") == 1:
            lines.append({"kind": "camera", "pod": cam["i"]})
            self._log("the spectator camera watches")
        elif cam:
            self._log("the spectator camera is not ready: the match goes on without it")
        opts = {"time_limit": int(self.settings.get("time_limit") or 10), "night": int(self.settings.get("night") or 0),
                "visibility": int(self.settings.get("visibility") or 0), "weather": int(self.settings.get("weather") or 0),
                "heat": self.flag("heat"), "splash": self.flag("splash"),
                "friendly_fire": 100 * self.flag("friendly_fire"), "unlimited_ammo": 1 - self.flag("limited_ammo"),
                # (the pods write their match records - the scoreboard - only for a battle report)
                "print": True}
        radar = self.radar()
        if radar is not None:
            opts["radar"] = radar
        self.con.launch({"mode": int(self.settings.get("mode") or 15), "map": self.settings.get("map"),
                         "options": opts, "lines": lines})
        self.phase = "loading"
        self.launched_at = time.time()
        self._log("set up on the console: loading")
        threading.Thread(target=self._follow, name="mw4-follow", daemon=True).start()

    def _follow(self):
        seen_live = False
        quiet = 0
        while True:
            time.sleep(1.5)
            job = self.con.state().get("job", {})
            step = job.get("step")
            if step == "failed":
                self.error = job.get("error") or "the console could not start the match"
                break
            if step == "running" and self.phase != "running":
                self.phase = "running"
                self.started = time.time()
                self._log("the match is on")
                self._camera_window(True)
            if self.phase == "running":
                pods = self.console_pods()
                lost = [s["pod"] for s in self.seats if (pods.get(pod_name(s["pod"])) or {}).get("game_link") == 0]
                if lost and not self.stop_flag:
                    self.error = "the game on pod %s stopped during the match" % ", ".join(map(str, lost))
                    self._log(self.error)
                    break
                live = any((pods.get(pod_name(s["pod"])) or {}).get("game_state") in (2, 3) for s in self.seats)
                if live:
                    seen_live, quiet = True, 0
                elif seen_live or time.time() - self.started > 30:
                    quiet += 1
                    if quiet >= 2:
                        self._log("the match is over")
                        break
            if self.stop_flag and self.phase != "running":
                break
            if self.stopped_at and time.time() - self.stopped_at > 40:
                self._log("the pods never said that the match ended: closed without them")
                break
            self.on_change()
        time.sleep(3)                   # the pods' records finished
        self._camera_window(False)
        self.phase = "ended"
        self.on_change()

    def _camera_window(self, on):
        """The camera over the spectator's screen while the match runs; off it after, for the results
        (between matches its game shows only a waiting screen)."""
        if not getattr(self, "camera", False):
            return
        mon = spectator_monitor()
        for pid in camera_pids():
            if on and mon:
                move_to_monitor(pid, mon)
            else:
                move_off_screen(pid)

    def end(self):
        self.stop_flag = True
        self.stopped_at = self.stopped_at or time.time()
        self._log("ended by the operator")
        try:
            self.con.end()
        except Exception as e:
            self._log("ending: %s" % e)

    def take_record(self, rec):
        """A seated pod's match record ({"players": [...]}) for the board."""
        if rec and rec.get("players"):
            self.board = rec["players"]
            self.on_change()

    def remaining(self):
        if self.phase != "running" or not self.started:
            return None
        return max(0, int(self.length - (time.time() - self.started)))

    def standings(self):
        seat_of = {s["pilot"].lower(): s for s in self.seats}
        rows = []
        for p in self.board:
            s = seat_of.get((p.get("name") or "").lower())
            rows.append({"pod": s["pod"] if s else "CPU", "pilot": p.get("name"), "vehicle": p.get("mech"),
                         "score": p.get("score", 0), "kills": p.get("kills", 0), "deaths": p.get("deaths", 0),
                         "cpu": not s})
        if not rows:
            rows = [{"pod": s["pod"], "pilot": s["pilot"], "vehicle": describe_seat_for(self.edition, s)["vehicle"],
                     "score": 0, "kills": 0, "deaths": 0, "cpu": False} for s in self.seats]
        rows.sort(key=lambda r: (-r["score"], -r["kills"], r["deaths"]))
        for r in rows:
            r["place"] = 1 + sum(1 for o in rows if o["score"] > r["score"])
        return rows

    def state(self):
        return {"phase": self.phase, "length": self.length, "remaining": self.remaining(),
                "standings": self.standings(), "error": self.error, "log": self.log_lines[-12:],
                "live_scores": False}           # (the pods write their record as the match ends)


# ------------------------------------------------------------ the pod's side
def pod_start_for(edition, pod_settings, windowed, run=None):
    """Firestorm's pod side - Launcher.exe through fsrun.exe, which starts
    the pod's MW4 and waits for the console - in the edition's folder; any
    left from before (its MW4 takes one console a run) stopped first."""
    fsl = launcher_module("fslauncher")
    game = folder(edition)
    fsrun = os.path.join(game, "fsrun.exe")
    if not os.path.isfile(fsrun):
        raise ValueError("%s is not on this pod (%s)" % (edition, fsrun))
    stop_pod_side()
    # The radar: MW4 draws it turned for a monitor on its side, so a pod whose
    # monitor stands so (its [radar] rotate 90/270) shows it as drawn; on a
    # landscape monitor the shim turns it upright (shim.ini [radar] rotate).
    prot = pod_settings.int("radar", "rotate", 0) if pod_settings else 0
    conf.set_ini(os.path.join(game, "shim.ini"), "radar", "rotate", "0" if prot in (90, 270) else "90")
    pod_game_path(game)
    # Even motion: each frame on screen for the same number of refreshes - two on the pods' 120 Hz monitors,
    # 60 fps (the shim's min_refreshes = auto; without it the R5 430's 12-15 ms frames were shown one, two or
    # three refreshes apart: 19% 69% 10%; with it 99% two, 24 December 2026). The pod's MW4 only.
    conf.set_ini(os.path.join(game, "shim.ini"), "shim.ctcl2", "min_refreshes", "auto")
    # The MFDs read back every second frame (30 a second): each read waits for the card, 0.8-1.7 ms of the
    # game thread's frame on the R5 430 at every frame, half that so.
    conf.set_ini(os.path.join(game, "shim.ini"), "shim.ctcl2", "mfd_every", "2")
    # The pod's MW4 above the PC's other programs: the same frames, the worst in each 10 s 32 ms -> 20 on Factory.
    conf.set_ini(os.path.join(game, "shim.ini"), "shim.ctcl2", "priority", "above_normal")
    if edition == "ultimate":
        pod_graphics(game, pod_settings.get("graphics", "ultimate", "fast") if pod_settings else "fast")
    log.info("starting %s's pod side", edition)
    return subprocess.Popen([fsrun, "-exe", "Launcher.exe"], cwd=game, creationflags=NO_WINDOW)


# Ultimate's renderer on a pod ([graphics] ultimate in pod.ini), as [d3d11.ctcl2] in its shim.ini - the
# pod's MW4 only. Measured on the pods' AMD R5 430 (1 GB) at 2560x1080, a 5-minute match on Alpine
# (24 December 2026): the release's own settings (scale 2, 4x MSAA, ambient occlusion, shadow maps) 8-10
# fps, the card's memory full; "fast" 65-67 fps throughout; "shadows" (a 1024 sun map from the frame's
# draws, no G-buffer) 49. The costly parts were drawing at twice the size, and what the G-buffer turned on:
# the shim's own world (see below; the G-buffer pass itself is 1-2 ms of the card's); bloom and anisotropic
# filtering cost about nothing.
# With the occlusion and sun shadow at half size (ao_half; at 1920x1080 120 Hz, BigCity): "shadows" 47 ->
# 61 fps, "shadows_ao" (and ambient occlusion) 53.
# (mlr_replace=0: the game draws its own world, with its light maps. Without the G-buffer the shim's own world had
# never started anyway - its texture search ran in the G-buffer's pass only - so these stay as they were measured.)
GRAPHICS = {
    "fast": ["scale=1", "msaa=1", "ssao=0", "sun_shadows=0", "mlr_shadows=0", "sun_far_range=0", "mlr_replace=0",
             "mlr_gbuffer=0"],
    "shadows": ["scale=1", "msaa=1", "ssao=0", "sun_far_range=0", "sun_map_size=1024", "mlr_gbuffer=0",
                "mlr_shadows=0", "ao_half=1", "mlr_replace=0"],
    "shadows_ao": ["scale=1", "msaa=1", "ssao=1", "sun_far_range=0", "sun_map_size=1024", "mlr_gbuffer=0",
                   "mlr_shadows=0", "ao_half=1", "ssao_taps=6", "mlr_replace=0"],     # (6 taps, not 12: 2-2.7 ms less, unpaced 49 -> 57 fps on BigCity)
    # The release's look on the pods' card: the shim's own world, sun shadows from its meshes (kept on the card) to
    # 1.5 km, the G-buffer (without it the shadows broke up into a stipple), ambient occlusion - drawn at the
    # screen's size with 2x MSAA and FXAA (2x MSAA cost no more than 1x; twice the size does not fit in 1 GB).
    # Unpaced at 1920x1080, two bots (24 December 2026): BigCity 32 fps, Alpine 40, Coliseum 36, Grassland 34,
    # Jungle 34, Factory 27 - the GPU the limit (the post ~11 ms).
    "full": ["scale=1", "msaa=2", "fxaa=1", "ssao=1", "ao_half=1", "ssao_taps=6", "sun_shadows=1", "sun_method=map",
             "sun_map_size=2048", "sun_far_range=1500", "mlr_replace=1", "mlr_shadows=1", "mlr_gbuffer=1", "detail_aniso=2"],
    "strong": [],                   # the shim.ini's own [d3d11], as on a strong card (twice the size, 4x MSAA)
}


def pod_graphics(game, choice):
    """[d3d11.ctcl2] in the game's shim.ini made the choice's (none for "full"); the rest left as it is."""
    keys = GRAPHICS.get(choice, GRAPHICS["fast"])
    ini = os.path.join(game, "shim.ini")
    try:
        with open(ini, encoding="latin-1") as f:
            lines = f.read().splitlines()
    except OSError:
        return
    out, skip = [], False
    for l in lines:
        t = l.strip()
        if t.startswith("[") and t.endswith("]"):
            skip = t[1:-1].strip().lower() == "d3d11.ctcl2"
        if not skip:
            out.append(l)
    while out and not out[-1].strip():
        out.pop()
    if keys:
        out += ["", "[d3d11.ctcl2]", "; the pod's [graphics] ultimate = %s (TeslaTech writes this section)" % choice] + keys
    if out != lines:
        with open(ini, "w", encoding="latin-1", newline="\r\n") as f:
            f.write("\n".join(out) + "\n")
        log.info("Ultimate's graphics on this pod: %s", choice)


def pod_game_path(game):
    """ctcl.ini's [Games] 1= - what the pod's Launcher.exe starts when the console asks - names fsrun.exe by
    full path: in a folder copied from another PC (a release, an install) it names that PC's, and the pod's
    MW4 never starts. Pointed at this folder's, its arguments kept (the launcher's relocate() does the same
    when the launcher app starts, which a TeslaTech pod never runs)."""
    ini = os.path.join(game, "ctcl.ini")
    try:
        with open(ini, encoding="latin-1") as f:
            lines = f.read().splitlines()
    except OSError:
        return
    sec, cmd = "", None
    for l in lines:
        t = l.strip()
        if t.startswith("[") and t.endswith("]"):
            sec = t[1:-1].strip().lower()
        elif sec == "games" and t.split("=", 1)[0].strip() == "1" and "=" in t:
            cmd = t.split("=", 1)[1]
            break
    want = os.path.join(game, "fsrun.exe")
    m = re.match(r'\s*"?(.*?fsrun\.exe)"?(.*)$', cmd or "", re.I)
    args = m.group(2) if m else " -mechview 1 -tmfds 1 -3dt -ctcltype 2 /gosnoblade"
    if m and os.path.normcase(os.path.abspath(m.group(1))) == os.path.normcase(want):
        return
    conf.set_ini(ini, "Games", "1", want + args)
    log.info("ctcl.ini: the pod's game is %s", want)


def warm(console=False):
    """What the first Firestorm or Ultimate setup after power-on waits for, done beforehand (in the background,
    at start-up): the launcher's modules imported, and Windows asked for its processes once - that starts
    PowerShell, whose first start after power-on is slow. On the first pod the first setup took 6.7 s before
    its game side even started, a later one 1.1 s (24 December 2026)."""
    t0 = time.time()
    try:
        launcher_module("fslauncher").processes(fresh=True)
        if console:
            launcher_module("console")
    except Exception as e:      # (only a head start: the setup does it all again if this fails)
        log.info("warm-up: %s", e)
        return
    log.info("warm-up: the launcher's modules and the process list ready in %.1f s", time.time() - t0)


def stop_pod_side():
    fsl = launcher_module("fslauncher")
    old = [p["pid"] for p in fsl.processes(fresh=True) if p["role"] in ("pod", "pod launcher")]
    if old:
        subprocess.run(["taskkill", "/F"] + sum([["/PID", str(p)] for p in old], []), capture_output=True,
                       creationflags=NO_WINDOW)
        time.sleep(1.5)


def pod_running():
    fsl = launcher_module("fslauncher")
    return any(p["role"] == "pod" for p in fsl.processes())       # (asked of Windows at most every 1.5 s)


def latest_record(edition, since=0):
    """The newest match record this pod's MW4 wrote since `since` (seconds)."""
    career = launcher_module("career")
    files = [f for f in glob.glob(os.path.join(folder(edition), "mw4files", "ctcl2", "*.pr"))
             if os.path.getmtime(f) >= since]
    if not files:
        return None
    try:
        return career.read_record(max(files, key=os.path.getmtime))
    except Exception as e:
        log.warning("reading a match record: %s", e)
        return None


def make(edition):
    """The adapter module's functions for one edition."""
    class A:
        GAME_ID = edition
        MW4 = True              # its pod side starts at setup and runs on between matches
        MAX_SEATS = 16          # MW4's console takes 16 players, its bots among them

        @staticmethod
        def schema():
            return schema_for(edition)

        @staticmethod
        def describe_seat(seat):
            return describe_seat_for(edition, seat)

        @staticmethod
        def Match(settings, seats, on_change=None):
            return MW4Match(edition, settings, seats, on_change)

        @staticmethod
        def pod_start(pod_settings, windowed, run=None):
            return pod_start_for(edition, pod_settings, windowed, run)

        @staticmethod
        def pod_stop():
            stop_pod_side()

        @staticmethod
        def pod_game_running():
            return pod_running()

        @staticmethod
        def record(since=0):
            return latest_record(edition, since)
    return A


firestorm = make("firestorm")
ultimate = make("ultimate")
