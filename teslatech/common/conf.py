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
            self.c.read(self.path, encoding="utf-8")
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
