#!/usr/bin/env python3
"""mechcap: capture 'Mechs' 3D models from the game, for the Mech Bay.

The pod's own 'Mech is never drawn (the cockpit view; the radar's turning 'Mech before LAUNCH is not
drawn by MLR), so the 'Mech to capture flies as the bot: the pod sits in slot 1 (from assign.ini, the
console's shim fills it in), a Target Practice bot (it stands) goes in slot 2 with the chassis asked
for, by the console's control port (its own pointer); LOAD and LAUNCH by the real mouse (the button
ignores the shim's pointer). After LAUNCH the shim is asked ("mlrcap") every few seconds for every
MLR shape drawn in 0.4 s - geometry, uv, textures - into <game>\\mlrcap\\<chassis>-NN.txt, textures in
mlrcap\\tex\\ (named as d3d11\\textures' HD pictures are). tools/mech2gltf.py picks the capture with
the bot nearest and makes a model of it. Bots keep their own camo and unit (the console has no camo
or unit numbers for a bot).

usage: mechcap.py --game C:\\path\\to\\MW4 (--chassis "Mad Cat,Atlas" | --all) [--secs 30] [--redo]
"""
import argparse
import glob
import os
import re
import socket
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
from mechcat import Centre, log, Ini, CTL  # noqa: E402
from fslauncher import CHASSIS             # noqa: E402

CONSOLE = ("127.0.0.1", 9101)


def capture(c, game, tag):
    before = set(glob.glob(os.path.join(game, "mlrcap", "cap-*.txt")))
    c.sock.sendto(b"mlrcap", CTL)
    until = time.time() + 6
    while time.time() < until:
        for f in set(glob.glob(os.path.join(game, "mlrcap", "cap-*.txt"))) - before:
            try:
                if open(f, encoding="latin-1").read().rstrip().split("\n")[-1].startswith("end"):
                    dst = os.path.join(game, "mlrcap", tag + ".txt")
                    if os.path.exists(dst):
                        os.remove(dst)
                    os.replace(f, dst)
                    return dst
            except OSError:
                pass
        time.sleep(0.25)
    return None


class Console:
    def __init__(self):
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

    def cmd(self, s, wait=0.1):
        self.sock.sendto(s.encode(), CONSOLE)
        time.sleep(wait)

    def pick(self, x, y, n):                     # a list opened, Home, Down to the entry, Enter (as fill_list)
        self.cmd("click %d %d" % (x, y), 0.4)
        self.cmd("vkey 24")
        for _ in range(n - 1):
            self.cmd("vkey 28", 0.06)
        self.cmd("vkey 0D", 0.5)


def one(a, game, chassis, tag):
    pos = sorted(CHASSIS, key=str.lower).index(chassis) + 1
    ctcl = Ini(os.path.join(game, "ctcl.ini"))
    pod_ip = [k for k, v in ctcl.items("teslas") if not k.startswith(("#", "*"))][0]
    assign = os.path.join(game, "profiles", "assign.ini")
    keep = open(assign, encoding="latin-1").read() if os.path.exists(assign) else None
    for f in glob.glob(os.path.join(game, "mlrcap", tag + "-*.txt")):
        os.remove(f)
    c, con = Centre(game), Console()
    try:
        with open(assign, "w", encoding="latin-1") as f:   # the pod: a light 'Mech, out of the way
            f.write("[%s]\nname=Capture\nmech=Flea\nmech_index=0\nchassis_pos=%d\ncamo=1\nunit=1\n"
                    % (pod_ip, sorted(CHASSIS, key=str.lower).index("Flea") + 1))
        ok = False
        for attempt in range(2):
            c.stop()
            for f in glob.glob(os.path.join(game, "shim-*.log")):
                try:
                    os.remove(f)
                except OSError:
                    pass
            subprocess.run(["powershell", "-NoProfile", "-ExecutionPolicy", "Bypass", "-File", c.ps1, "-Game", game,
                            "-NoPrint"], capture_output=True, text=True, timeout=180)
            con_log = os.path.join(game, "shim-ctcl1.log")
            until = time.time() + 90
            while time.time() < until:                   # the console's shim has filled in slot 1
                try:
                    if "profiles: the console's slot 1" in open(con_log, encoding="latin-1", errors="replace").read():
                        break
                except OSError:
                    pass
                time.sleep(0.5)
            else:
                log("%s: slot 1 was not filled in (try %d)" % (chassis, attempt + 1))
                continue
            time.sleep(1.5)
            con.cmd("click 178 141", 0.5)                # slot 2's player list
            con.cmd("click 90 188", 0.6)                 # a bot: Target Practice (it stands)
            con.pick(323, 141, pos)                      # its 'Mech
            con.cmd("pointer off", 0.3)
            lamps = c.lines(r"RIO from game: 84")
            c.click_console(672, 580)                    # LOAD (the real mouse: the button ignores the shim's pointer)
            if not c.wait_for(r"RIO from game: 84", lamps, 60):
                log("%s: LOAD did not take (try %d)" % (chassis, attempt + 1))
                continue
            time.sleep(2)
            missions = c.lines(r"mfd\d+: first frame")
            c.click_console(672, 580)                    # LAUNCH
            if c.wait_for(r"mfd\d+: first frame", missions, 60):
                ok = True
                break
            log("%s: LAUNCH did not take (try %d)" % (chassis, attempt + 1))
        if not ok:
            raise SystemExit("no match")
        time.sleep(6)
        t0, n = time.time(), 0
        while time.time() - t0 < a.secs:
            capture(c, game, "%s-%02d" % (tag, n))
            n += 1
            time.sleep(max(0.0, a.every - 1))
        log("%s: %d captures" % (chassis, n))
    finally:
        c.stop()
        if keep is None:
            try:
                os.remove(assign)
            except OSError:
                pass
        else:
            with open(assign, "w", encoding="latin-1") as f:
                f.write(keep)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--game", required=True)
    ap.add_argument("--chassis", default="", help="chassis, comma-separated")
    ap.add_argument("--all", action="store_true", help="every chassis")
    ap.add_argument("--redo", action="store_true", help="capture again what is captured")
    ap.add_argument("--secs", type=int, default=30, help="how long to capture after LAUNCH")
    ap.add_argument("--every", type=float, default=3)
    a = ap.parse_args()
    game = os.path.abspath(a.game)
    todo = sorted(CHASSIS, key=str.lower) if a.all else [x.strip() for x in a.chassis.split(",") if x.strip()]
    for ch in todo:
        if ch not in CHASSIS:
            sys.exit("no chassis called %s" % ch)
    for ch in todo:
        tag = re.sub(r"[^A-Za-z0-9_.-]+", "_", ch)
        if not a.redo and glob.glob(os.path.join(game, "mlrcap", tag + "-[0-9]*.txt")):
            log("%s: captured already" % ch)
            continue
        t0 = time.time()
        try:
            one(a, game, ch, tag)
        except SystemExit as e:
            log("%s: %s" % (ch, e))
        log("%s: %.0f s" % (ch, time.time() - t0))


if __name__ == "__main__":
    main()
