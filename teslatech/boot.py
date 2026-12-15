"""What Windows starts at sign-in on a TeslaTech machine (in place of the
desktop, install/setup-kiosk.ps1): the pod or console program, kept running.

    python\\pythonw.exe teslatech\\boot.py pod|console [--windowed]

If the program stops it is started again (after a pause that grows if it
keeps falling over). Its exit code says what to do instead:
    3  exit to Windows: start the desktop (Explorer) and stop
    4  restart now
    5  an update is waiting: install it, then start again

An update (console/updates.py) is unpacked beside this folder as
teslatech.new; before starting the program this swaps it in - the running
program cannot (its libraries are in use) - keeping the version it replaced
as teslatech.old-<version> (the last two), for going back to.
"""
import os
import shutil
import subprocess
import sys
import time

PKG = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(PKG)
EXIT_TO_WINDOWS, EXIT_RESTART, EXIT_INSTALL = 3, 4, 5
NEW = os.path.join(ROOT, "teslatech.new")
LOCK = os.path.join(ROOT, "teslatech.swap.lock")


def version_of(folder):
    try:
        with open(os.path.join(folder, "VERSION")) as f:
            return f.read().strip()
    except OSError:
        return "0"


def install_pending():
    """teslatech.new in place of teslatech, if it is there. On a PC with two
    of these (the console and the pilots server) one swaps; the other finds
    nothing left to do. A folder still in use is tried again for a while."""
    if not os.path.isdir(NEW) or not os.path.isfile(os.path.join(NEW, "boot.py")):
        return False
    try:
        fd = os.open(LOCK, os.O_CREAT | os.O_EXCL | os.O_WRONLY)
    except FileExistsError:
        try:
            if time.time() - os.path.getmtime(LOCK) > 120:
                os.remove(LOCK)         # left by a swap that never finished
        except OSError:
            pass
        for _ in range(60):             # the other one is at it
            if not os.path.isdir(NEW):
                break
            time.sleep(1)
        return False
    try:
        new_v, old_v = version_of(NEW), version_of(PKG)
        old = os.path.join(ROOT, "teslatech.old-" + old_v)
        for attempt in range(30):
            try:
                if os.path.isdir(old):
                    shutil.rmtree(old)
                os.rename(PKG, old)
                try:
                    os.rename(NEW, PKG)
                except OSError:
                    os.rename(old, PKG)
                    raise
                log("installed version %s (%s kept as %s)" % (new_v, old_v, os.path.basename(old)))
                olds = sorted((d for d in os.listdir(ROOT) if d.startswith("teslatech.old-")),
                              key=lambda d: os.path.getmtime(os.path.join(ROOT, d)))
                for d in olds[:-2]:
                    shutil.rmtree(os.path.join(ROOT, d), ignore_errors=True)
                return True
            except OSError as e:
                if attempt == 0:
                    log("installing %s: %s - trying again" % (new_v, e))
                time.sleep(1)
        log("could not install version %s: its folder stayed in use" % new_v)
        return False
    finally:
        os.close(fd)
        try:
            os.remove(LOCK)
        except OSError:
            pass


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
        install_pending()
        started = time.time()
        code = subprocess.call(args, cwd=ROOT)
        if code == EXIT_TO_WINDOWS:
            log("exit to Windows")
            subprocess.Popen([os.path.join(os.environ.get("WINDIR", r"C:\Windows"), "explorer.exe")])
            return
        if code == EXIT_INSTALL:
            log("an update to install")
            pause = 1.0
            continue
        if code == EXIT_RESTART:
            log("restart")
            pause = 1.0
            continue
        log("the %s stopped (exit %s); starting it again" % (role, code))
        pause = 1.0 if time.time() - started > 60 else min(pause * 2, 30.0)
        time.sleep(pause)


if __name__ == "__main__":
    main()
