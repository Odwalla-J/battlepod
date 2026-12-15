"""The console's side of updates (common/updates.py has the packages).

A USB stick with a package plugged into the console is noticed within a few
seconds; the operator chooses Install (Settings, Updates). Then:

    1. the package is copied onto the console (data\\updates\\), so the
       stick can come out
    2. each pod that is older is told to fetch it - from this PC, on the
       centre's network (TCP 8897) - and install it; the pods restart into it
    3. once they have (or after five minutes, for any that did not), the
       console unpacks it for itself, the pilots server here restarts into
       it, and the console does too

A pod that was off catches up from the Pods screen (Update) once it is back.
"""
import json
import logging
import os
import shutil
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from ..common import conf, proto, updates

log = logging.getLogger("updates")
FILE_PORT = 8897
EXIT_INSTALL = 5


class Updater:
    def __init__(self, console):
        self.con = console
        self.found = None               # the newest package on a stick, newer than something here
        self.job = {"step": "idle", "version": None, "pods": {}, "error": ""}
        self.dir = os.path.dirname(conf.data_path("updates", "x"))
        threading.Thread(target=self._scan, name="update-scan", daemon=True).start()
        threading.Thread(target=self._serve, name="update-files", daemon=True).start()

    # ---- the stick
    def _scan(self):
        while True:
            try:
                extra = [d for d in (self.con.s.get("updates", "folder"),) if d]
                pkgs = updates.find_packages(extra)
                versions = [conf.version()] + [p.get("version") or "0" for p in self.con.pod_list() if p["online"]]
                oldest = min(versions, key=updates.vtuple)
                best = pkgs[0] if pkgs and updates.newer(pkgs[0]["version"], oldest) else None
                if (best or {}).get("path") != (self.found or {}).get("path"):
                    if best:
                        log.info("an update on %s: version %s", best["path"], best["version"])
                    self.found = best
                    self.con.bump()
            except Exception as e:
                log.warning("looking for updates: %s", e)
            time.sleep(4)

    # ---- the pods fetch it from here
    def _serve(self):
        d = self.dir

        class H(BaseHTTPRequestHandler):
            def log_message(self, *a):
                pass

            def do_GET(self):
                name = os.path.basename(self.path)
                f = os.path.join(d, name)
                if not proto.lan(self.client_address[0]) or not name.startswith(updates.PREFIX) or not os.path.isfile(f):
                    self.send_response(404)
                    self.end_headers()
                    return
                self.send_response(200)
                self.send_header("Content-Type", "application/zip")
                self.send_header("Content-Length", str(os.path.getsize(f)))
                self.end_headers()
                with open(f, "rb") as fh:
                    shutil.copyfileobj(fh, self.wfile)

        try:
            ThreadingHTTPServer(("0.0.0.0", FILE_PORT), H).serve_forever()
        except OSError as e:
            log.error("cannot serve updates to the pods on %d: %s", FILE_PORT, e)

    # ---- installing
    def install(self):
        if self.job["step"] in ("copying", "pods", "console"):
            raise ValueError("an update is already going in")
        if not self.found:
            raise ValueError("no update found: plug in the USB stick with it")
        pkg = dict(self.found)
        self.job = {"step": "copying", "version": pkg["version"], "pods": {}, "error": ""}
        threading.Thread(target=self._install, args=(pkg,), name="update", daemon=True).start()
        self.con.bump()
        return {"message": "Installing version %s" % pkg["version"]}

    def push(self, key):
        """One pod (back online later) sent the newest package here."""
        names = sorted((n for n in os.listdir(self.dir) if n.startswith(updates.PREFIX) and n.endswith(".zip")),
                       key=lambda n: updates.vtuple(n[len(updates.PREFIX):-4]))
        if not names:
            raise ValueError("no update on the console yet")
        name = names[-1]
        version = name[len(updates.PREFIX):-4]
        ip = self.con.pod_address(key)
        return self._send(ip, name, version, updates.sha256(os.path.join(self.dir, name)))

    def _send(self, ip, name, version, digest):
        url = "http://%s:%d/%s" % (proto.own_ip(), FILE_PORT, name)
        return proto.call(ip, "/update", {"url": url, "version": version, "sha256": digest}, timeout=10)

    def _install(self, pkg):
        j = self.job
        try:
            name = os.path.basename(pkg["path"])
            local = os.path.join(self.dir, name)
            if os.path.abspath(pkg["path"]) != os.path.abspath(local):
                shutil.copyfile(pkg["path"], local + ".part")
                os.replace(local + ".part", local)
            digest = updates.sha256(local)
            if not updates.manifest(local):
                raise ValueError("the copy on the console is damaged")
            # the pods first, while this PC still serves the package
            j["step"] = "pods"
            targets = [p for p in self.con.pod_list() if p["online"] and p["num"]
                       and updates.newer(pkg["version"], p.get("version") or "0")]
            for p in targets:
                try:
                    out = self._send(p["address"], name, pkg["version"], digest)
                    j["pods"][p["num"]] = "updating"
                    log.info("pod %d: %s", p["num"], out.get("message"))
                except (OSError, ValueError) as e:
                    j["pods"][p["num"]] = "failed: %s" % e
            self.con.bump()
            until = time.time() + 300
            while time.time() < until:
                pods = {p["num"]: p for p in self.con.pod_list()}
                for n, st in list(j["pods"].items()):
                    p = pods.get(n) or {}
                    if st.startswith("failed") or st == "done":
                        continue
                    if p.get("online") and p.get("version") == pkg["version"]:
                        j["pods"][n] = "done"
                    elif (p.get("updating") or {}).get("step") == "failed":
                        j["pods"][n] = "failed: " + (p["updating"].get("error") or "")
                if all(st == "done" or st.startswith("failed") for st in j["pods"].values()):
                    break
                self.con.bump()
                time.sleep(2)
            for n, st in j["pods"].items():
                if not (st == "done" or st.startswith("failed")):
                    j["pods"][n] = "failed: did not come back with the new version"
            self.con.bump()
            # then this PC
            if updates.newer(pkg["version"], conf.version()):
                j["step"] = "console"
                self.con.bump()
                updates.stage(local)
                log.info("version %s unpacked here: the pilots server and the console restart into it", pkg["version"])
                self.con.restart_server_for_update()
                time.sleep(2)
                os._exit(EXIT_INSTALL)
            j["step"] = "done"
        except Exception as e:
            log.exception("installing an update")
            j["step"], j["error"] = "failed", str(e)
        self.con.bump()

    def state(self):
        return {"version": conf.version(), "found": {k: v for k, v in (self.found or {}).items() if k != "path"} or None,
                "job": self.job}
