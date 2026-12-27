"""The TeslaTech server: the pilots, their garages and their stats - what
players change on their phones (the Mech Bay) and what the console seats and
reports to. It runs on the console PC for now ([server] in console.ini points
the console at it); it is built to move to the centre's own server later.

Pilots are the Mech Bay's (game\\profiles\\profiles.json - the launcher's
roster, so the launcher and the pods' shims keep working): name, PIN, the
Firestorm garage ('Mechs in five slots, a primary). TeslaTech adds to each:

    garages   {game: {"slots": [5 x ride or null], "primary": n}} for
              BattleTech 3.0, Red Planet and Red Planet 4.0 (Firestorm and
              Ultimate share the Mech Bay's own); a ride is the game's seat
              settings (games/<game>.py schema: vehicle, colour, badge...)
    stats     {garage: {matches, wins, podiums, best, score, kills, deaths, last}}

API (JSON):
    /mechbay/...                 the Mech Bay itself (launcher/mechbay.py): sign in, PIN,
                                 the Firestorm garage, the phone pages
    GET  /mechbay/api/games      the garages a pilot has, and each one's ride settings
    GET  /mechbay/api/garage?game=G
    PUT  /mechbay/api/garage     {game, slot, ride or null}
    PUT  /mechbay/api/garage/primary {game, slot}
    GET  /mechbay/api/stats?game=G   their stats there, and the game's leaderboard
    GET  /api/roster             (the console) every pilot: id, name, primary for each game
    POST /api/results            (the console) a match's results: the pilots' stats

    python -m teslatech.server.main [--port 8770]
"""
import json
import logging
import logging.handlers
import os
import re
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlparse

from ..common import conf, proto
from ..common.games import GAMES

log = logging.getLogger("server")
PORT = 8770
SLOTS = 5
GARAGE_OF = {g["id"]: g["garage"] for g in GAMES}              # ultimate -> firestorm
OWN_GARAGES = ["bt3", "redplanet", "rp4"]                      # the ones TeslaTech keeps (Firestorm's is the bay's)


def launcher_module(name):
    d = conf.find_dir("launcher")
    if d not in sys.path:
        sys.path.insert(0, d)
    return __import__(name)


class HTTPServer(ThreadingHTTPServer):
    # On Windows SO_REUSEADDR lets a second program bind a port already in
    # use, both then answering at random: a second server must fail instead.
    allow_reuse_address = False
    request_queue_size = 64     # a page of pictures on several phones at once (5: some refused)


class Server:
    def __init__(self):
        h = logging.handlers.RotatingFileHandler(conf.data_path("logs", "server.log"), maxBytes=1 << 20,
                                                 backupCount=3, encoding="utf-8")
        h.setFormatter(logging.Formatter("%(asctime)s %(levelname)s %(name)s: %(message)s"))
        logging.getLogger().addHandler(h)
        logging.getLogger().setLevel(logging.INFO)
        if sys.stderr:
            logging.getLogger().addHandler(logging.StreamHandler())
        fsl = launcher_module("fslauncher")
        mechbay = launcher_module("mechbay")
        career = launcher_module("career")
        self.game = conf.find_dir("game")
        self.pilots = fsl.Pilots(self.game)
        self.careers = career.Careers(self.game)
        self.bay = mechbay.MechBay(self.game, self.pilots.mechs, fsl.CHASSIS,
                                   lambda c, v: bool(self.pilots.index_of(c, v)), None, self.pilots.lock,
                                   careers=lambda roster: self.careers.summary(roster))
        self.mech_table = {ed: fsl.mech_table(conf.find_dir(f)) for ed, f in (("firestorm", "game"),
                                                                              ("ultimate", "game-combined"))}
        self.schemas = {}
        log.info("TeslaTech server, version %s, pilots in %s", conf.version(), self.bay._path())

    # ------------------------------------------------------------ the games' ride settings
    def schema(self, gid):
        if gid not in self.schemas:
            from ..games import adapter
            ad = adapter(gid)
            sc = ad.schema() if ad else {"seat": []}
            self.schemas[gid] = [f for f in sc["seat"]]
        return self.schemas[gid]

    def games(self):
        out = [{"id": "firestorm", "name": "BattleTech: Firestorm & Ultimate", "bay": True}]
        names = {g["id"]: g["name"] for g in GAMES}
        for gid in OWN_GARAGES:
            g = {"id": gid, "name": names[gid], "fields": [
                {"key": f["key"], "label": f["label"], "options": [list(o[:3]) for o in f["options"]],
                 "default": f["default"]} for f in self.schema(gid)]}
            models = self.models_of(gid)
            if models:
                g["models"] = models
            out.append(g)
        return {"games": out}

    def models_of(self, gid):
        """The game's own 3D models, if tools/podgltf.py has put them in the Mech Bay's models folder
        (models/<game>/index.json): for each vehicle the setup offers, the model and its colour table, and
        which of the setup's fields make the paint."""
        try:
            with open(os.path.join(self.bay.models, gid, "index.json"), encoding="utf-8") as fh:
                idx = json.load(fh)
        except (OSError, ValueError, AttributeError):
            return None
        return {"scheme": idx.get("scheme") or [], "vehicles": {
            k: {"name": v.get("name", ""), "chassis": v.get("chassis"), "variant": v.get("variant"),
                "stats": v.get("stats") or [], "weapons": v.get("weapons") or [], "equipment": v.get("equipment") or [],
                "glb": "models/%s/%s" % (gid, v["glb"]),
                "colours": "models/%s/%s" % (gid, v["colours"])} for k, v in idx.get("vehicles", {}).items()}}

    def clean_ride(self, gid, ride):
        if ride is None:
            return None
        out = {}
        for f in self.schema(gid):
            v = str(ride.get(f["key"], f["default"]))
            if v not in [str(o[0]) for o in f["options"]]:
                raise ValueError("%s: no such choice" % f["label"])
            out[f["key"]] = v
        out["nickname"] = str(ride.get("nickname") or "")[:20]
        return out

    # ------------------------------------------------------------ a signed-in pilot's garages
    def _who(self, token):
        mb = launcher_module("mechbay")
        try:
            return self.bay._who(token)
        except mb.BayError as e:
            raise PermissionError(str(e))

    def _edit(self, pid, fn):
        with self.pilots.lock:
            r = self.bay._read()
            p = next((x for x in r if x.get("id") == pid), None)
            if not p:
                raise PermissionError("no such pilot")
            out = fn(p)
            self.bay._write(r)
            return out

    @staticmethod
    def garage_of(p, gid):
        g = (p.get("garages") or {}).get(gid) or {}
        slots = (list(g.get("slots") or []) + [None] * SLOTS)[:SLOTS]
        pr = g.get("primary", 0)
        if not (isinstance(pr, int) and 0 <= pr < SLOTS and slots[pr]):
            pr = next((i for i, s in enumerate(slots) if s), 0)
        return {"slots": slots, "primary": pr}

    def get_garage(self, token, gid):
        if gid not in OWN_GARAGES:
            raise ValueError("no such garage")
        p = self._who(token)
        return self.garage_of(p, gid)

    def set_slot(self, token, gid, slot, ride):
        if gid not in OWN_GARAGES or not (isinstance(slot, int) and 0 <= slot < SLOTS):
            raise ValueError("no such garage or slot")
        ride = self.clean_ride(gid, ride)
        pid = self._who(token)["id"]

        def f(p):
            g = self.garage_of(p, gid)
            g["slots"][slot] = ride
            p.setdefault("garages", {})[gid] = g
            p["garages"][gid] = self.garage_of(p, gid)
            return p["garages"][gid]
        return self._edit(pid, f)

    def set_primary(self, token, gid, slot):
        pid = self._who(token)["id"]

        def f(p):
            g = self.garage_of(p, gid)
            if not (isinstance(slot, int) and 0 <= slot < SLOTS and g["slots"][slot]):
                raise ValueError("an empty slot cannot be the primary")
            g["primary"] = slot
            p.setdefault("garages", {})[gid] = g
            return g
        return self._edit(pid, f)

    # ------------------------------------------------------------ stats
    def stats(self, token, gid):
        me = self._who(token)
        roster = self.bay._read()
        board = []
        for p in roster:
            s = (p.get("stats") or {}).get(gid)
            if s and s.get("matches"):
                board.append({"name": p["name"], "me": p["id"] == me["id"], "matches": s["matches"],
                              "wins": s.get("wins", 0), "score": s.get("score", 0), "best": s.get("best")})
        board.sort(key=lambda b: (-b["wins"], -b["score"]))
        for i, b in enumerate(board):
            b["place"] = i + 1
        mine = {k: v for k, v in ((me.get("stats") or {}).get(gid) or {}).items() if k != "seen"}
        return {"me": mine, "board": board[:10] + [b for b in board[10:] if b["me"]], "pilots": len(board)}

    def take_results(self, res):
        """A match's results from the console: each seated pilot's stats."""
        gid = GARAGE_OF.get(res.get("game"), res.get("game"))
        rows = [r for r in res.get("standings") or [] if not r.get("cpu")]
        of = len(res.get("standings") or [])
        with self.pilots.lock:
            roster = self.bay._read()
            by_id = {p.get("id"): p for p in roster}
            by_name = {p.get("name", "").lower(): p for p in roster}
            done = []
            for r in rows:
                p = by_id.get(r.get("pilot_id")) or by_name.get((r.get("pilot") or "").lower())
                if not p:
                    continue            # a guest
                s = p.setdefault("stats", {}).setdefault(gid, {"matches": 0, "wins": 0, "podiums": 0, "best": None,
                                                              "score": 0, "kills": 0, "deaths": 0})
                if res.get("id") and res["id"] in s.setdefault("seen", []):
                    continue            # the same match sent twice
                s["seen"] = (s["seen"] + [res.get("id")])[-50:]
                place = int(r.get("place") or of or 1)
                score = int(r.get("score") or 0)
                s["matches"] += 1
                s["wins"] += 1 if place == 1 and of > 1 else 0
                s["podiums"] += 1 if place <= 3 and of > 1 else 0
                s["best"] = score if s["best"] is None else max(s["best"], score)
                s["score"] += score
                s["kills"] += int(r.get("kills") or 0)
                s["deaths"] += int(r.get("deaths") or 0)
                s["last"] = res.get("ended") or time.strftime("%Y-%m-%d %H:%M")
                p["matches"] = p.get("matches", 0) + 1
                done.append(p["name"])
            self.bay._write(roster)
        log.info("results of %s %s: %s", res.get("game"), res.get("id"), ", ".join(done) or "no pilots of ours")
        return {"counted": done}

    # ------------------------------------------------------------ the console's roster
    def roster(self):
        """Every pilot, and their primary for each game, as the console seats them."""
        out = []
        for p in self.bay._read():
            if not p.get("name"):
                continue
            garages = {}
            for gid in OWN_GARAGES:
                g = self.garage_of(p, gid)
                if g["slots"][g["primary"]]:
                    garages[gid] = {k: v for k, v in g["slots"][g["primary"]].items() if k != "nickname"}
            mechs = self.bay._slots(p)
            pr = p.get("primary", 0)
            m = mechs[pr] if isinstance(pr, int) and 0 <= pr < SLOTS else None
            if m:
                for ed in ("firestorm", "ultimate"):
                    t = self.mech_table[ed]
                    idx = next((i for i, (c, v) in enumerate(t) if c == m["chassis"] and v == (m.get("variant") or "")), None)
                    if idx is not None:
                        garages[ed] = {"vehicle": str(idx), "camo": str(m.get("camo", 1)), "unit": str(m.get("unit", 1))}
            out.append({"id": p["id"], "name": p["name"], "garages": garages,
                        "stats": {g: {k: v for k, v in s.items() if k != "seen"} for g, s in (p.get("stats") or {}).items()}})
        out.sort(key=lambda x: x["name"].lower())
        return {"pilots": out, "at": time.time()}

    # ------------------------------------------------------------ HTTP
    def serve(self, port):
        srv = self

        class H(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *a):
                pass

            def send(self, code, data, ctype="application/json"):
                body = data if isinstance(data, bytes) else json.dumps(data).encode("utf-8")
                self.send_response(code)
                self.send_header("Content-Type", ctype)
                self.send_header("Content-Length", str(len(body)))
                self.send_header("Cache-Control", "no-store")
                self.end_headers()
                self.wfile.write(body)

            def handle_any(self, method):
                u = urlparse(self.path)
                q = parse_qs(u.query)
                n = int(self.headers.get("Content-Length") or 0)
                raw = self.rfile.read(n) if n else b""
                tok = self.headers.get("X-MechBay-Token", "")
                try:
                    body = json.loads(raw or b"{}") if method in ("POST", "PUT") else {}
                    # TeslaTech's own calls
                    if u.path == "/mechbay/api/games" and method == "GET":
                        return self.send(200, srv.games())
                    if u.path == "/mechbay/api/garage" and method == "GET":
                        return self.send(200, srv.get_garage(tok, q.get("game", [""])[0]))
                    if u.path == "/mechbay/api/garage" and method == "PUT":
                        return self.send(200, srv.set_slot(tok, body.get("game"), body.get("slot"), body.get("ride")))
                    if u.path == "/mechbay/api/garage/primary" and method == "PUT":
                        return self.send(200, srv.set_primary(tok, body.get("game"), body.get("slot")))
                    if u.path == "/mechbay/api/stats" and method == "GET":
                        return self.send(200, srv.stats(tok, GARAGE_OF.get(q.get("game", [""])[0], "")))
                    if u.path.startswith("/api/"):
                        if not proto.lan(self.client_address[0]):
                            return self.send(403, {"error": "the centre's own network only"})
                        if u.path == "/api/roster" and method == "GET":
                            return self.send(200, srv.roster())
                        if u.path == "/api/results" and method == "POST":
                            return self.send(200, srv.take_results(body))
                        if u.path == "/api/exit" and method == "POST":     # the console's: an update to put in
                            if self.client_address[0] != "127.0.0.1":
                                return self.send(403, {"error": "the console's own"})
                            code = 5 if body.get("code") == 5 else 4
                            self.send(200, {"ok": True})
                            threading.Timer(0.5, lambda: os._exit(code)).start()
                            return
                        if u.path == "/api/ping":
                            return self.send(200, {"ok": True, "version": conf.version()})
                        return self.send(404, {"error": "no such call"})
                    if u.path.startswith("/art/") and method == "GET":     # the games' pictures (rp4rt)
                        parts = [x for x in u.path.split("/")[2:] if x not in ("", ".", "..")]
                        f = os.path.join(conf.find_dir(parts[0], "art"), *parts[1:]) if len(parts) >= 2 else ""
                        if parts and parts[0] in OWN_GARAGES and os.path.isfile(f):
                            with open(f, "rb") as fh:
                                return self.send(200, fh.read(), "image/png")
                        return self.send(404, {"error": "not found"})
                    if u.path.startswith("/mechbay/cards/") and method == "GET":     # the center's title cards, as the console's
                        name = u.path[len("/mechbay/cards/"):]
                        f = os.path.join(conf.find_dir("console-art"), name)
                        if re.fullmatch(r"\w+\.jpg", name) and os.path.isfile(f):
                            with open(f, "rb") as fh:
                                return self.send(200, fh.read(), "image/jpeg")
                        return self.send(404, {"error": "not found"})
                    # the Mech Bay itself
                    if u.path in ("", "/"):
                        self.send_response(302)
                        self.send_header("Location", "/mechbay/")
                        self.send_header("Content-Length", "0")
                        self.end_headers()
                        return
                    r = srv.bay.handle(method, u.path, self.headers, raw)
                    if r is None:
                        return self.send(404, {"error": "not found"})
                    code, data, ctype = r
                    return self.send(code, data, ctype)
                except PermissionError as e:
                    return self.send(401, {"error": str(e) or "sign in again"})
                except ValueError as e:
                    return self.send(400, {"error": str(e)})
                except Exception as e:
                    log.exception("%s %s", method, u.path)
                    return self.send(500, {"error": str(e)})

            def do_GET(self):
                self.handle_any("GET")

            def do_POST(self):
                self.handle_any("POST")

            def do_PUT(self):
                self.handle_any("PUT")

        try:
            httpd = HTTPServer(("0.0.0.0", port), H)
        except OSError as e:
            log.error("port %d is taken (%s): is another server running?", port, e)
            raise SystemExit(1)
        httpd.daemon_threads = True
        log.info("serving on port %d (phones: http://%s:%d/mechbay/)", port, proto.own_ip(), port)
        httpd.serve_forever()


def main():
    port = PORT
    if "--port" in sys.argv:
        port = int(sys.argv[sys.argv.index("--port") + 1])
    Server().serve(port)


if __name__ == "__main__":
    main()
