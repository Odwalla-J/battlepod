"""What Windows starts at sign-in on a TeslaTech machine (in place of the
desktop, install/setup-kiosk.ps1): the pod or console program, kept running.

    python\\pythonw.exe teslatech\\boot.py pod|console [--windowed]

If the program stops it is started again (after a pause that grows if it
keeps falling over). Its exit code says what to do instead:
    3  exit to Windows: start the desktop (Explorer) and stop
    4  restart now
"""
import os
import subprocess
import sys
import time

PKG = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(PKG)
EXIT_TO_WINDOWS, EXIT_RESTART = 3, 4


def log(msg):
    path = os.path.join(ROOT, "data", "logs", "boot.log")
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with open(path, "a", encoding="utf-8") as f:
        f.write("%s %s\n" % (time.strftime("%Y-%m-%d %H:%M:%S"), msg))


def child(role):
    """The program itself, in this process. The bundled Python (the
    embeddable kind) puts neither the current folder nor the script's on
    the path, so TeslaTech's root goes on it here."""
    import runpy
    sys.path.insert(0, ROOT)
    import teslatech  # noqa: F401  (its vendor/ onto the path)
    sys.argv = [sys.argv[0]] + sys.argv[3:]
    runpy.run_module("teslatech.%s.main" % role, run_name="__main__", alter_sys=True)


def main():
    if len(sys.argv) > 2 and sys.argv[1] == "--child":
        return child(sys.argv[2])
    role = sys.argv[1] if len(sys.argv) > 1 else "pod"
    if role not in ("pod", "console", "server"):
        sys.exit("boot.py pod|console|server")
    py = sys.executable
    args = [py, os.path.abspath(__file__), "--child", role] + sys.argv[2:]
    pause = 1.0
    log("starting the %s" % role)
    while True:
        started = time.time()
        code = subprocess.call(args, cwd=ROOT)
        if code == EXIT_TO_WINDOWS:
            log("exit to Windows")
            subprocess.Popen([os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "explorer.exe")])
            return
        if code == EXIT_RESTART:
            log("restart")
            pause = 1.0
            continue
        log("the %s stopped (exit %s); starting it again" % (role, code))
        pause = 1.0 if time.time() - started > 60 else min(pause * 2, 30.0)
        time.sleep(pause)


if __name__ == "__main__":
    main()
