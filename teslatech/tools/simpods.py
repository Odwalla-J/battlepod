"""Simulated pods: test the console with a full house on one PC.

    ..\\FirestormPlay\\python\\python.exe teslatech\\tools\\simpods.py start [N]   (default 4)
    ..\\FirestormPlay\\python\\python.exe teslatech\\tools\\simpods.py stop

Each simulated pod is the real pod program (pod/main.py) on its own loopback
address - pod 1 on 127.0.0.11, pod 2 on 127.0.0.12 ... - with its own data
folder (%TEMP%\\teslatech-sim\\podN, its number and name already set), no
screens drawn, a stand-in for the game, no audio and no power commands. The
console (on this PC) finds them like any other pods. A real pod on this PC
(127.0.0.1 / its LAN address) is left alone. `stop` ends the ones `start`
started (their process ids in %TEMP%\\teslatech-sim\\pids.txt), with their
stand-in games.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
BASE = os.path.join(tempfile.gettempdir(), "teslatech-sim")
PIDS = os.path.join(BASE, "pids.txt")


def addr(n):
    return "127.0.0.%d" % (10 + n)


def start(count):
    stop(quiet=True)
    pids = []
    for n in range(1, count + 1):
        data = os.path.join(BASE, "pod%d" % n)
        os.makedirs(data, exist_ok=True)
        ini = os.path.join(data, "pod.ini")
        if not os.path.isfile(ini):
            with open(ini, "w", encoding="utf-8") as fh:
                fh.write("[pod]\nnumber = %d\nname = Sim pod %d\n" % (n, n))
        env = dict(os.environ, TESLATECH_DATA=data, TESLATECH_SIM_ADDR=addr(n), TESLATECH_SIM_HEADLESS="1",
                   TESLATECH_SIM_NOGAME="1", TESLATECH_NO_AUDIO="1", TESLATECH_NO_POWER="1")
        with open(os.path.join(data, "out.log"), "w") as log:
            p = subprocess.Popen([sys.executable, os.path.join(ROOT, "teslatech", "boot.py"), "--child", "pod"],
                                 cwd=ROOT, env=env, stdout=log, stderr=subprocess.STDOUT,
                                 creationflags=0x08000000 | 0x00000200)
        pids.append(p.pid)
        print("pod %d on %s (data %s)" % (n, addr(n), data))
    with open(PIDS, "w") as fh:
        fh.write("\n".join(str(p) for p in pids))


def stop(quiet=False):
    try:
        with open(PIDS) as fh:
            pids = [int(x) for x in fh.read().split()]
    except (OSError, ValueError):
        pids = []
    for pid in pids:                    # (/T: its stand-in game with it)
        subprocess.run(["taskkill", "/PID", str(pid), "/T", "/F"], capture_output=True)
    if os.path.exists(PIDS):
        os.remove(PIDS)
    if not quiet:
        print("stopped %d simulated pod%s" % (len(pids), "" if len(pids) == 1 else "s"))


def main(argv):
    if argv[1:2] == ["start"]:
        start(int(argv[2]) if len(argv) > 2 else 4)
    elif argv[1:2] == ["stop"]:
        stop()
    else:
        print(__doc__)


if __name__ == "__main__":
    main(sys.argv)
