"""mechbay_serve.py - the Mech Bay on its own: a small web server for it alone, without the launcher.

    python mechbay_serve.py --game C:\\path\\to\\MW4 [--port 8765] [--host 127.0.0.1]

For trying it out, and the start of serving it at the makerspace (phones on the network: --host
0.0.0.0). Seats are the launcher's to change: here a primary chosen is written to the pilot's
profile, and the launcher seats it at the next seating.
"""
import argparse
import os
import re
import sys
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import career  # noqa: E402
import mechbay  # noqa: E402
from fslauncher import CHASSIS, Pilots  # noqa: E402

# The game's pictures the bay shows: the livery's and the 'Mechs' portraits.
GAME_FILES = re.compile(r"^(hsh/Mechs/[^/\\]+\.bmp|profiles/livery/(camo|unit)_\d\d\.png|profiles/portraits/[^/\\]+\.png)$", re.I)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--game", required=True)
    ap.add_argument("--port", type=int, default=8765)
    ap.add_argument("--host", default="127.0.0.1")
    a = ap.parse_args()
    game = os.path.abspath(a.game)
    pilots = Pilots(game)
    careers = career.Careers(game)
    bay = mechbay.MechBay(game, pilots.mechs, CHASSIS, lambda c, v: bool(pilots.index_of(c, v)), lock=pilots.lock,
                          careers=careers.summary)

    class H(BaseHTTPRequestHandler):
        def log_message(self, *x):
            pass

        def send(self, code, data, ctype):
            if not isinstance(data, bytes):
                import json
                data = json.dumps(data).encode()
            self.send_response(code)
            self.send_header("Content-Type", ctype)
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(data)

        def go(self, method):
            n = int(self.headers.get("Content-Length") or 0)
            if n > 65536:
                return self.send(413, {"error": "too big"}, "application/json")
            raw = self.rfile.read(n) if n else b""
            path = self.path.split("?")[0]
            if path in ("/", ""):
                self.send_response(302)
                self.send_header("Location", "/mechbay/")
                self.end_headers()
                return
            if method == "GET" and path.startswith("/game/"):
                import urllib.parse
                rel = urllib.parse.unquote(path[6:])
                f = os.path.join(game, *rel.split("/"))
                if not GAME_FILES.match(rel) or not os.path.isfile(f):
                    return self.send(404, {"error": "not found"}, "application/json")
                with open(f, "rb") as fh:
                    return self.send(200, fh.read(), "image/png" if f.lower().endswith(".png") else "image/bmp")
            r = bay.handle(method, path, self.headers, raw)
            if r is None:
                return self.send(404, {"error": "not found"}, "application/json")
            self.send(*r)

        def do_GET(self):
            self.go("GET")

        def do_POST(self):
            self.go("POST")

        def do_PUT(self):
            self.go("PUT")

    srv = ThreadingHTTPServer((a.host, a.port), H)
    print("the Mech Bay: http://%s:%d/mechbay/" % (a.host if a.host != "0.0.0.0" else "127.0.0.1", a.port), flush=True)
    srv.serve_forever()


if __name__ == "__main__":
    main()
