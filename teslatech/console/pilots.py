"""The pilots the operator seats, and where the results go: the TeslaTech
server ([server] url in console.ini; server/main.py), with a copy kept here
so the centre plays on when the server cannot be reached.

    load()      the roster: the server's, kept in data\\roster-cache.json; if
                the server does not answer, that copy (and, before there was
                ever one, the Mech Bay's roster file beside the game)
    Uploads     a match's results queued in data\\upload\\ and sent in order
                whenever the server answers - nothing lost while it is away

Each pilot: {"id", "name", "garages": {game: the primary's seat settings}}.
"""
import json
import logging
import os
import threading
import time
import urllib.error
import urllib.request

from ..common import conf

log = logging.getLogger("pilots")
DEFAULT_URL = "http://127.0.0.1:8770"
_state = {"source": "", "at": 0, "error": ""}


def server_url(settings):
    return (settings.get("server", "url", DEFAULT_URL) or DEFAULT_URL).rstrip("/")


def _get(url, timeout=3):
    with urllib.request.urlopen(url, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8"))


def _post(url, body, timeout=5):
    req = urllib.request.Request(url, data=json.dumps(body).encode("utf-8"), method="POST",
                                 headers={"Content-Type": "application/json"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return json.loads(r.read().decode("utf-8") or "{}")


def load(settings):
    cache = conf.data_path("roster-cache.json")
    try:
        d = _get(server_url(settings) + "/api/roster")
        tmp = cache + ".new"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(d, f)
        os.replace(tmp, cache)
        _state.update(source="server", at=time.time(), error="")
        return d["pilots"]
    except (OSError, ValueError, KeyError) as e:
        _state["error"] = str(getattr(e, "reason", e))
    try:
        with open(cache, encoding="utf-8") as f:
            d = json.load(f)
        _state.update(source="cache", at=d.get("at", 0))
        return d["pilots"]
    except (OSError, ValueError, KeyError):
        pass
    _state.update(source="roster file", at=0)
    return _roster_file()


def _roster_file():
    """Before the console has ever reached a server: the Mech Bay's roster
    beside the game, as it is (no garages but Firestorm's)."""
    try:
        with open(os.path.join(conf.find_dir("game", "profiles"), "profiles.json"), encoding="utf-8") as f:
            raw = json.load(f)
    except (OSError, ValueError):
        return []
    return sorted(({"id": p.get("id") or p["name"], "name": p["name"], "garages": {}}
                   for p in raw if isinstance(p, dict) and p.get("name")), key=lambda p: p["name"].lower())


class Uploads:
    """Results waiting for the server, sent oldest first."""

    def __init__(self, settings):
        self.s = settings
        self.dir = os.path.dirname(conf.data_path("upload", "x"))
        self.wake = threading.Event()
        self.last_ok = 0
        self.last_error = ""
        self.online = None              # the server answered the last ping
        threading.Thread(target=self._loop, name="uploads", daemon=True).start()

    def add(self, results):
        name = "%s-%s.json" % (time.strftime("%Y%m%d-%H%M%S"), results.get("id", "match"))
        tmp = os.path.join(self.dir, name + ".new")
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(results, f)
        os.replace(tmp, os.path.join(self.dir, name))
        self.wake.set()

    def waiting(self):
        try:
            return sorted(f for f in os.listdir(self.dir) if f.endswith(".json"))
        except OSError:
            return []

    def _loop(self):
        while True:
            try:
                _get(server_url(self.s) + "/api/ping", timeout=3)
                self.online = True
            except (OSError, ValueError):
                self.online = False
            for name in self.waiting():
                path = os.path.join(self.dir, name)
                try:
                    with open(path, encoding="utf-8") as f:
                        res = json.load(f)
                    out = _post(server_url(self.s) + "/api/results", res)
                    os.remove(path)
                    self.last_ok, self.last_error = time.time(), ""
                    log.info("results uploaded: %s (%s)", name, ", ".join(out.get("counted") or []) or "no pilots")
                except (OSError, ValueError, urllib.error.URLError) as e:
                    self.last_error = str(getattr(e, "reason", e))
                    break               # the server is away: the rest wait their turn
            self.wake.wait(30)
            self.wake.clear()

    def status(self):
        return {"queue": len(self.waiting()), "last_ok": self.last_ok, "error": self.last_error, "online": self.online,
                "roster": dict(_state), "url": server_url(self.s)}
