"""The games' files read once after start-up, so Windows keeps them in memory: the centre's PCs have 16 GB
and mechanical disks. Measured on the first pod (24 December 2026): Ultimate's first match after power-on
took 52 s to be playing (both MW4s starting 36.6 s, the map 15.5 s); with its files in memory 15 s
(7.1 + 8.3), on a map not loaded before too.

It runs on a thread of its own at Windows' background priority - the lowest I/O priority - and stops
while busy() says a game is starting or running: on a mechanical disk even the lowest priority costs
the game a seek at every turn - a match set up while the preload read took 104 s to be ready instead
of 37. Each file is read through in 1 MB pieces, nothing kept.
A folder's files are read in the order the folders are given. Ultimate's HD pictures (d3d11\\textures)
are left when their compressed copies are there (d3d11\\textures-bc): the shim reads those instead.
"""
import ctypes
import logging
import os
import threading
import time

log = logging.getLogger("preload")
THREAD_MODE_BACKGROUND_BEGIN = 0x00010000
CHUNK = 1 << 20


def _skip(dirpath, names):
    """Folders not worth reading: caches, logs, and the HD pictures where their compressed copies are."""
    keep = []
    for n in names:
        low = n.lower()
        if low in ("__pycache__", "logs", "dump", ".git"):
            continue
        if low == "textures" and os.path.isdir(os.path.join(dirpath, "textures-bc")):
            continue
        keep.append(n)
    return keep


def _wait(busy):
    """While busy(): the seconds waited."""
    waited = 0.0
    while busy and busy():
        time.sleep(0.5)
        waited += 0.5
    return waited


def _run(dirs, done, busy):
    try:
        ctypes.windll.kernel32.SetThreadPriority(ctypes.windll.kernel32.GetCurrentThread(), THREAD_MODE_BACKGROUND_BEGIN)
    except Exception:
        pass
    t0, files, size, paused = time.time(), 0, 0, 0.0
    for d in dirs:
        if not os.path.isdir(d):
            continue
        for dirpath, dirnames, filenames in os.walk(d):
            dirnames[:] = _skip(dirpath, dirnames)
            for f in filenames:
                paused += _wait(busy)
                try:
                    with open(os.path.join(dirpath, f), "rb", buffering=0) as fh:
                        while True:
                            paused += _wait(busy)
                            b = fh.read(CHUNK)
                            if not b:
                                break
                            size += len(b)
                    files += 1
                except OSError:
                    pass
    log.info("preloaded %d files, %.1f GB, in %.0f s%s", files, size / 2 ** 30, time.time() - t0,
             " (%.0f s of it waiting for a game)" % paused if paused else "")
    if done:
        done(files, size, time.time() - t0)


def start(dirs, done=None, busy=None):
    """Read these folders' files in the background, waiting while busy(); done(files, bytes, seconds) when
    finished."""
    th = threading.Thread(target=_run, args=(list(dirs), done, busy), name="preload", daemon=True)
    th.start()
    return th
