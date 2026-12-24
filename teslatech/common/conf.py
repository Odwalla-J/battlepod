"""Where TeslaTech keeps things, and its settings files.

    <root>\\teslatech\\   the program (replaced by updates)
    <root>\\python\\      the Python it runs on
    <root>\\data\\        this machine's own: settings (pod.ini, console.ini),
                         logs - never touched by an update
"""
import configparser
import os
import threading

HERE = os.path.dirname(os.path.abspath(__file__))
PKG = os.path.dirname(HERE)                     # ...\teslatech
ROOT = os.path.dirname(PKG)
DATA = os.environ.get("TESLATECH_DATA") or os.path.join(ROOT, "data")
ASSETS = os.path.join(PKG, "assets")


def version():
    try:
        with open(os.path.join(PKG, "VERSION")) as f:
            return f.read().strip()
    except OSError:
        return "0"


def data_path(*parts):
    p = os.path.join(DATA, *parts)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    return p


class Settings:
    """An ini file of this machine's settings: read once, written whole on
    each change (they change rarely: a pod's number, its calibration)."""

    def __init__(self, name, defaults=None):
        self.path = data_path(name)
        self.lock = threading.Lock()
        self.c = configparser.RawConfigParser(interpolation=None)
        self.c.optionxform = str
        for sec, kv in (defaults or {}).items():
            self.c.add_section(sec)
            for k, v in kv.items():
                self.c.set(sec, k, str(v))
        try:
            self.c.read(self.path, encoding="utf-8-sig")     # (a byte-order mark from a Windows tool too)
        except configparser.Error:
            pass

    def get(self, sec, key, default=""):
        return self.c.get(sec, key) if self.c.has_option(sec, key) else default

    def int(self, sec, key, default=0):
        try:
            return int(self.get(sec, key, default))
        except ValueError:
            return default

    def set(self, sec, key, value):
        with self.lock:
            if not self.c.has_section(sec):
                self.c.add_section(sec)
            self.c.set(sec, key, str(value))
            tmp = self.path + ".new"
            with open(tmp, "w", encoding="utf-8", newline="\r\n") as f:
                self.c.write(f)
            os.replace(tmp, self.path)


def find_dir(*rel):
    """A folder of the release, beside the teslatech folder (rp4/game, game/...): in
    development (the battlepod repo), the release folder beside the repo."""
    p = os.path.join(ROOT, *rel)
    if os.path.isdir(p):
        return p
    dev = os.path.join(os.path.dirname(ROOT), "FirestormPlay", *rel)
    return dev if os.path.isdir(dev) else p


def set_ini(path, sec, key, value):
    """Set one key of a Windows ini file in place, the rest left as it is."""
    try:
        with open(path, encoding="latin-1") as f:
            lines = f.read().splitlines()
    except OSError:
        lines = []
    start = end = None
    for i, l in enumerate(lines):
        t = l.strip()
        if t.startswith("[") and t.endswith("]"):
            if start is not None and end is None:
                end = i
            if t[1:-1].strip().lower() == sec.lower():
                start, end = i, None
    if start is None:
        lines += ["", "[%s]" % sec, "%s=%s" % (key, value)]
    else:
        end = len(lines) if end is None else end
        for i in range(start + 1, end):
            k = lines[i].split("=", 1)[0].strip()
            if "=" in lines[i] and k.lower() == key.lower():
                lines[i] = "%s=%s" % (key, value)
                break
        else:
            while end > start + 1 and not lines[end - 1].strip():
                end -= 1
            lines.insert(end, "%s=%s" % (key, value))
    with open(path, "w", encoding="latin-1", newline="\r\n") as f:
        f.write("\n".join(lines).strip("\n") + "\n")
