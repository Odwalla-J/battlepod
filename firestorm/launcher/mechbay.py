"""mechbay.py - the Mech Bay: pilots sign in (name and PIN), keep up to five 'Mechs in numbered
slots, each with its variant, camo and unit, and mark one the primary - the one a pod loads when
the pilot is seated in it.

Self-contained (the standard library alone): the launcher mounts it under /mechbay/ (fslauncher.py
make_handler), and it can be served on its own later (a makerspace's server, phones). Its pages are
launcher\\mechbay\\ (index.html, mechbay.js, mechbay.css, vendor\\three - three.js, MIT); the 'Mechs'
models are the game's own, captured (tools\\mechcap.py, mech2gltf.py) into
<game>\\profiles\\mechbay\\models\\<chassis>.glb - game material, kept beside the game.

Pilots are the launcher's: profiles\\profiles.json, each one now also with
  mechs   - five slots, each null or {chassis, variant, camo, unit, nickname}
  primary - the primary's slot (0-4)
  pin     - {salt, hash}: PBKDF2-SHA256 of the PIN (4-8 digits)
and the primary's chassis, variant, camo and unit kept in the profile's own fields too, as the
launcher's seats (profiles\\assign.ini) and Pilots page read them. A pilot without a PIN (made on the
Pilots page) sets one on first signing in.

API (JSON; a session's token in the X-MechBay-Token header):
  POST /mechbay/api/signin   {name, pin}          -> {token, pilot}   (a new PIN for a pilot without one)
  POST /mechbay/api/pilots   {name, pin}          -> {token, pilot}   (a new pilot)
  POST /mechbay/api/signout
  GET  /mechbay/api/me                            -> {pilot}
  PUT  /mechbay/api/slot     {slot, mech|null}    -> {pilot}
  PUT  /mechbay/api/primary  {slot}               -> {pilot}
  PUT  /mechbay/api/name     {name}               -> {pilot}           (the pilot renamed; careers follow the id)
  PUT  /mechbay/api/pin      {old, new}           -> {ok}              (the pilot's other sessions end)
  GET  /mechbay/api/career                        -> {me, board}       (their stats; the highscore list)
  GET  /mechbay/api/app                           -> {apk}             (is MechBay.apk here to download)
  GET  /mechbay/api/catalog                       -> chassis, variants, specs, livery pictures, models

The page: index.html, for phones and computers alike (mobile.html, the phones' until December 2026, leads there).
"""
import hashlib
import json
import os
import re
import secrets
import threading
import time
import urllib.parse

SLOTS = 5
NAME_MAX = 15            # the console's name box (fslauncher.NAME_MAX)
CAMOS, UNITS = 16, 17
SESSION_SECS = 12 * 3600
HERE = os.path.dirname(os.path.abspath(__file__))
WEB = os.path.join(HERE, "mechbay")
TYPES = {".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8", ".css": "text/css; charset=utf-8",
         ".png": "image/png", ".jpg": "image/jpeg", ".glb": "model/gltf-binary", ".svg": "image/svg+xml",
         ".json": "application/json", ".ttf": "font/ttf",
         ".webmanifest": "application/manifest+json", ".apk": "application/vnd.android.package-archive"}


# The game's pictures the bay's pages show (the 'Mechs' portraits, the console's livery): the only game
# files a server of the bay hands out (GET /game/<path>).
GAME_FILES = re.compile(r"^(hsh/Mechs/[^/\\]+\.bmp|profiles/livery/(camo|unit)_\d\d\.png|profiles/portraits/[^/\\]+\.png)$", re.I)


def game_file(game, rel):
    """(code, data, content type) for one of GAME_FILES under the game folder."""
    f = os.path.join(game, *rel.split("/"))
    if not GAME_FILES.match(rel) or not os.path.isfile(f):
        return 404, {"error": "not found"}, "application/json"
    with open(f, "rb") as fh:
        return 200, fh.read(), "image/png" if f.lower().endswith(".png") else "image/bmp"


class BayError(Exception):
    def __init__(self, msg, code=400):
        super().__init__(msg)
        self.code = code


class MechBay:
    def __init__(self, game, catalog, chassis, variant_ok, on_change=None, lock=None, careers=None):
        """catalog() -> the launcher's Pilots.mechs() (chassis, variants, images, specs, livery);
        chassis - the 65 names; variant_ok(chassis, variant) -> bool; on_change(profile) after the
        primary or the name changed (the launcher seats the pilot again); lock - the one the roster's
        other writers hold; careers(roster) -> career.Careers.summary's list (None: no stats here)."""
        self.game = game
        self.dir = os.path.join(game, "profiles")
        self.models = os.path.join(self.dir, "mechbay", "models")
        self.livery = os.path.join(self.dir, "mechbay", "livery")         # tools\mechbay_livery.py: the game's camos and units
        self.livery_hd = os.path.join(self.dir, "mechbay", "livery_hd")   # tools\mechbay_hd.py: the camos at 1024
        self.catalog_fn, self.chassis, self.variant_ok, self.on_change = catalog, chassis, variant_ok, on_change
        self.careers = careers
        self.lock = lock or threading.Lock()
        self.sessions = {}               # token -> (pilot id, expiry)
        self.tries = {}                  # name -> (failures, until): a PIN guessed at is held off a while

    # ---- the roster file (the launcher's)
    def _path(self):
        return os.path.join(self.dir, "profiles.json")

    def _read(self):
        try:
            with open(self._path(), encoding="utf-8") as f:
                return json.load(f)
        except (OSError, ValueError):
            return []

    def _write(self, r):
        os.makedirs(self.dir, exist_ok=True)
        tmp = self._path() + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(r, f, indent=1)
        os.replace(tmp, self._path())

    @staticmethod
    def _slots(p):
        """The profile's five slots, made from its one 'Mech if it has none yet."""
        m = p.get("mechs")
        if not isinstance(m, list):
            m = [{"chassis": p.get("chassis") or "Loki", "variant": p.get("variant") or "",
                  "camo": p.get("camo", 1), "unit": p.get("unit", 1), "nickname": ""}]
        m = (m + [None] * SLOTS)[:SLOTS]
        return m

    def _sync(self, p):
        """The primary into the profile's own fields (what the seats and the Pilots page read)."""
        p["mechs"] = self._slots(p)
        pr = p.get("primary", 0)
        if not (isinstance(pr, int) and 0 <= pr < SLOTS and p["mechs"][pr]):
            pr = next((i for i, m in enumerate(p["mechs"]) if m), 0)
        p["primary"] = pr
        m = p["mechs"][pr]
        if m:
            p.update(chassis=m["chassis"], variant=m["variant"], camo=m["camo"], unit=m["unit"])

    @staticmethod
    def _view(p):
        return {"id": p["id"], "name": p["name"], "mechs": MechBay._slots(p), "primary": p.get("primary", 0),
                "matches": p.get("matches", 0), "created": p.get("created", "")}

    # ---- PINs and sessions
    @staticmethod
    def _hash(pin, salt):
        return hashlib.pbkdf2_hmac("sha256", pin.encode(), bytes.fromhex(salt), 120000).hex()

    @staticmethod
    def _check_pin(pin):
        if not re.match(r"^\d{4,8}$", pin or ""):
            raise BayError("a PIN is 4 to 8 digits")

    def _check_name(self, name):
        name = (name or "").strip()
        if not name:
            raise BayError("a pilot needs a name")
        if len(name) > NAME_MAX:
            raise BayError("a name is at most %d characters" % NAME_MAX)
        if not re.match(r"^[ -~]+$", name):
            raise BayError("names are plain letters, digits and punctuation")
        return name

    def _session(self, pid):
        tok = secrets.token_urlsafe(24)
        now = time.time()
        self.sessions = {t: v for t, v in self.sessions.items() if v[1] > now}
        self.sessions[tok] = (pid, now + SESSION_SECS)
        return tok

    def _who(self, token):
        v = self.sessions.get(token or "")
        if not v or v[1] < time.time():
            raise BayError("signed out: sign in again", 401)
        with self.lock:
            p = next((x for x in self._read() if x["id"] == v[0]), None)
        if not p:
            raise BayError("no such pilot any more", 401)
        return p

    # ---- the API's work
    def signin(self, name, pin):
        name = self._check_name(name)
        self._check_pin(pin)
        key = name.lower()
        f, until = self.tries.get(key, (0, 0))
        if until > time.time():
            raise BayError("too many wrong PINs: try again in %d s" % (until - time.time() + 1), 429)
        with self.lock:
            r = self._read()
            p = next((x for x in r if x["name"].lower() == key), None)
            if not p:
                raise BayError("no pilot called %s" % name, 404)
            if not p.get("pin"):                      # made on the Pilots page: this PIN is theirs from now
                salt = secrets.token_hex(16)
                p["pin"] = {"salt": salt, "hash": self._hash(pin, salt)}
                self._sync(p)
                self._write(r)
            elif not secrets.compare_digest(self._hash(pin, p["pin"]["salt"]), p["pin"]["hash"]):
                f += 1
                # held off after 5 misses: 30 s, doubling each miss after, an hour at most
                self.tries[key] = (f, time.time() + (min(3600, 30 * 2 ** (f - 5)) if f >= 5 else 0))
                raise BayError("that PIN is not %s's" % p["name"], 403)
            self.tries.pop(key, None)
            return {"token": self._session(p["id"]), "pilot": self._view(p)}

    def create(self, name, pin):
        name = self._check_name(name)
        self._check_pin(pin)
        with self.lock:
            r = self._read()
            if any(x["name"].lower() == name.lower() for x in r):
                raise BayError("there is already a pilot called %s" % name, 409)
            salt = secrets.token_hex(16)
            p = {"id": "%x" % int(time.time() * 1000), "created": time.strftime("%Y-%m-%d"), "matches": 0,
                 "name": name, "notes": "", "pin": {"salt": salt, "hash": self._hash(pin, salt)},
                 "mechs": [None] * SLOTS, "primary": 0}
            r.append(p)
            self._sync(p)
            self._write(r)
            return {"token": self._session(p["id"]), "pilot": self._view(p)}

    def _mech(self, m):
        if m is None:
            return None
        ch = m.get("chassis")
        if ch not in self.chassis:
            raise BayError("no 'Mech called %s" % ch)
        var = m.get("variant") or ""
        if var and not self.variant_ok(ch, var):
            raise BayError("no %s variant %s" % (ch, var))
        try:
            camo, unit = int(m.get("camo") or 1), int(m.get("unit") or 1)
        except (TypeError, ValueError):
            raise BayError("camo and unit are numbers")
        if not (1 <= camo <= CAMOS and 1 <= unit <= UNITS):
            raise BayError("camo is 1 to %d, unit 1 to %d" % (CAMOS, UNITS))
        nick = (m.get("nickname") or "").strip()[:20]
        if nick and not re.match(r"^[ -~]+$", nick):
            raise BayError("a nickname is plain letters, digits and punctuation")
        return {"chassis": ch, "variant": var, "camo": camo, "unit": unit, "nickname": nick}

    def _update(self, token, fn, reseat=False):
        me = self._who(token)
        with self.lock:
            r = self._read()
            p = next((x for x in r if x["id"] == me["id"]), None)
            if not p:
                raise BayError("no such pilot any more", 401)
            p["mechs"] = self._slots(p)
            was = (p.get("chassis"), p.get("variant"), p.get("camo"), p.get("unit"))
            fn(p)
            self._sync(p)
            self._write(r)
        if self.on_change and (reseat or was != (p.get("chassis"), p.get("variant"), p.get("camo"), p.get("unit"))):
            self.on_change(p)
        return {"pilot": self._view(p)}

    def set_slot(self, token, slot, mech):
        if not (isinstance(slot, int) and 0 <= slot < SLOTS):
            raise BayError("slots are 1 to %d" % SLOTS)
        m = self._mech(mech)

        def f(p):
            p["mechs"][slot] = m
            if m and not any(p["mechs"][i] for i in range(SLOTS) if i != slot):
                p["primary"] = slot                   # the first 'Mech is the primary
        return self._update(token, f)

    def set_primary(self, token, slot):
        if not (isinstance(slot, int) and 0 <= slot < SLOTS):
            raise BayError("slots are 1 to %d" % SLOTS)

        def f(p):
            if not p["mechs"][slot]:
                raise BayError("slot %d is empty" % (slot + 1))
            p["primary"] = slot
        return self._update(token, f)

    def rename(self, token, name):
        name = self._check_name(name)
        me = self._who(token)
        with self.lock:
            if any(x["name"].lower() == name.lower() and x["id"] != me["id"] for x in self._read()):
                raise BayError("there is already a pilot called %s" % name, 409)

        def f(p):
            p["name"] = name
        return self._update(token, f, reseat=True)          # (a seated pilot's name goes to the pod)

    def change_pin(self, token, old, new):
        self._check_pin(new)
        me = self._who(token)
        key = me["name"].lower()
        f, until = self.tries.get(key, (0, 0))
        if until > time.time():
            raise BayError("too many wrong PINs: try again in %d s" % (until - time.time() + 1), 429)
        with self.lock:
            r = self._read()
            p = next((x for x in r if x["id"] == me["id"]), None)
            if not p:
                raise BayError("no such pilot any more", 401)
            pin = p.get("pin")
            if pin and not secrets.compare_digest(self._hash(str(old or ""), pin["salt"]), pin["hash"]):
                f += 1
                self.tries[key] = (f, time.time() + (min(3600, 30 * 2 ** (f - 5)) if f >= 5 else 0))
                raise BayError("the current PIN is not right", 403)
            salt = secrets.token_hex(16)
            p["pin"] = {"salt": salt, "hash": self._hash(new, salt)}
            self._write(r)
        self.tries.pop(key, None)
        # signed in elsewhere with the old PIN: those sessions end, this one stays
        self.sessions = {t: v for t, v in self.sessions.items() if v[0] != me["id"] or t == token}
        return {"ok": True}

    def career(self, token, top=10):
        """The pilot's career and the highscore list (by experience, then score - the launcher's
        leaderboard order): its top, and the pilot's own place if lower."""
        me = self._who(token)
        if not self.careers:
            return {"me": None, "board": [], "error": "no stats here: they are kept on the console"}
        with self.lock:
            roster = self._read()
        rows = self.careers(roster)
        mine = next((c for c in rows if c.get("profile") == me["id"]), None)
        flown = sorted((c for c in rows if c.get("matches")), key=lambda c: (-c["xp"], -c["score"], c["name"].lower()))
        board = []
        for i, c in enumerate(flown):
            if i < top or c.get("profile") == me["id"]:
                board.append({"place": i + 1, "name": c["name"], "title": c.get("title"), "short": c.get("short"),
                              "rank": c.get("rank"), "xp": c["xp"], "matches": c["matches"], "kills": c["kills"],
                              "score": c["score"], "me": c.get("profile") == me["id"]})
        return {"me": mine, "board": board, "pilots": len(flown)}

    def catalog(self):
        c = self.catalog_fn()
        have = {}
        if os.path.isdir(self.models):
            for f in os.listdir(self.models):
                if f.lower().endswith(".glb"):
                    have[f[:-4]] = "models/" + urllib.parse.quote(f)
        c["models"] = {ch: have[model_name(ch)] for ch in self.chassis if model_name(ch) in have}
        paint = {"camo": {}, "unit": {}}
        for k, ext, n in (("camo", "jpg", CAMOS), ("unit", "png", UNITS)):
            for i in range(1, n + 1):
                f = "%s_%02d.%s" % (k, i, ext)
                if os.path.exists(os.path.join(self.livery_hd, f)):
                    paint[k][i] = "livery_hd/" + f
                elif os.path.exists(os.path.join(self.livery, f)):
                    paint[k][i] = "livery/" + f
        c["paint"] = paint
        return c

    # ---- HTTP
    def handle(self, method, path, headers, body):
        """(code, data, content type) for a request under /mechbay/, or None if it is not the bay's."""
        if not path.startswith("/mechbay"):
            return None
        rel = path[len("/mechbay"):].lstrip("/")
        if rel.startswith("api/"):
            return self._api(method, rel[4:], headers, body)
        if rel.startswith("models/"):
            return self._file(self.models, urllib.parse.unquote(rel[7:]))
        if rel.startswith("livery/"):
            return self._file(self.livery, urllib.parse.unquote(rel[7:]))
        if rel.startswith("livery_hd/"):
            return self._file(self.livery_hd, urllib.parse.unquote(rel[10:]))
        return self._file(WEB, rel or "index.html")

    def _file(self, root, rel):
        f = os.path.normpath(os.path.join(root, *rel.split("/")))
        if not f.startswith(os.path.normpath(root) + os.sep) or not os.path.isfile(f):
            return 404, {"error": "not found"}, "application/json"
        with open(f, "rb") as fh:
            return 200, fh.read(), TYPES.get(os.path.splitext(f)[1].lower(), "application/octet-stream")

    def _api(self, method, what, headers, body):
        try:
            b = json.loads(body or b"{}") if method in ("POST", "PUT") else {}
            tok = headers.get("X-MechBay-Token", "")
            if method == "GET" and what == "catalog":
                return 200, self.catalog(), "application/json"
            if method == "GET" and what == "app":      # the Android app, if it was put beside the pages
                return 200, {"apk": os.path.isfile(os.path.join(WEB, "MechBay.apk"))}, "application/json"
            if method == "GET" and what == "me":
                return 200, {"pilot": self._view(self._who(tok))}, "application/json"
            if method == "POST" and what == "signin":
                return 200, self.signin(b.get("name"), str(b.get("pin") or "")), "application/json"
            if method == "POST" and what == "pilots":
                return 200, self.create(b.get("name"), str(b.get("pin") or "")), "application/json"
            if method == "POST" and what == "signout":
                self.sessions.pop(tok, None)
                return 200, {"ok": True}, "application/json"
            if method == "PUT" and what == "slot":
                return 200, self.set_slot(tok, b.get("slot"), b.get("mech")), "application/json"
            if method == "PUT" and what == "primary":
                return 200, self.set_primary(tok, b.get("slot")), "application/json"
            if method == "PUT" and what == "name":
                return 200, self.rename(tok, b.get("name")), "application/json"
            if method == "PUT" and what == "pin":
                return 200, self.change_pin(tok, b.get("old"), str(b.get("new") or "")), "application/json"
            if method == "GET" and what == "career":
                return 200, self.career(tok), "application/json"
            return 404, {"error": "no such call"}, "application/json"
        except BayError as e:
            return e.code, {"error": str(e)}, "application/json"
        except ValueError:
            return 400, {"error": "not JSON"}, "application/json"


def model_name(chassis):
    """The model's file name for a chassis: "Mad Cat MKII" -> mad_cat_mkii."""
    return re.sub(r"[^a-z0-9]+", "_", chassis.lower()).strip("_")
