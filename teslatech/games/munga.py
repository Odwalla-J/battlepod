"""The Tesla Console's network protocol (its Munga.Net), as Red Planet 4
pods speak it: TCP to each pod's game on port 1501.

Every message is a 16-byte packet header - client, game id, the sending
host, a timestamp - then the message: its length (header of 12 included),
its id, flags, and its body; little-endian ints throughout.

    to a pod      StateQuery (client 4, id 3: requesting host)
                  EggFile    (client 0, id 3: sequence, egg length, this part's
                              length, 1000 bytes - lines ended by NULs)
                  RunMission (4, 5)   StopMission (4, 6: exit code)
                  AbortMission (4, 11: exit code)
    from a pod    StateResponse (5, 1: host, state, application)
                  AcknowledgeEggFile (0, 4)
                  ReadyToRun (5, 0)
                  VTVScored (5, 2: host)            a score zone reached
                  VTVKilled (5, 3: host, killer)
                  VTVBooster (5, 4: host, on)
                  VTVScoreUpdate (5, 5: host, score)
                  VTVDamaged (5, 6: host, damager, loss, points moved)
                  EndMission (5, 7: host, final score)

The hosts in these are the racers: 2 for the egg's first pilot, 3 for the
next, and so on (the Tesla Console's RPGame numbered them so).
"""
import socket
import struct
import threading
import time

PORT = 1501
STATES = ["initializing", "waiting for egg", "loading", "waiting for launch", "launching",
          "running", "ending", "stopping", "suspending", "resuming", "aborting", "creating"]
WAITING_EGG, LOADING, WAITING_LAUNCH, RUNNING = 1, 2, 3, 5
EVENTS = {0: "ready", 2: "scored", 3: "killed", 4: "booster", 5: "score", 6: "damaged", 7: "final"}


def packet(client, msg_id, body=b"", from_host=1):
    msg = struct.pack("<iii", 12 + len(body), msg_id, 0) + body
    return struct.pack("<iiii", client, 0, from_host, int(time.monotonic() * 1000) & 0x7FFFFFFF) + msg


def egg_packets(egg):
    """The egg as the console sent it: lines ended by NULs, 1000 bytes a part."""
    data = egg.replace("\r\n", "\0").replace("\n", "\0").encode("latin-1", "replace")
    out = []
    for i in range(0, max(len(data), 1), 1000):
        part = data[i:i + 1000]
        out.append(packet(0, 3, struct.pack("<iii", i // 1000, len(data), len(part)) + part.ljust(1000, b"\0")))
    return out


class Pod:
    """One pod's game, over the console's connection to it."""

    def __init__(self, address, on_event=None, log=None):
        self.address = address
        self.on_event = on_event or (lambda pod, name, ints: None)
        self.log = log or (lambda msg: None)
        self.sock = None
        self.state = None
        self.acked = False
        self.buf = b""

    def connect(self, timeout=2.0):
        self.sock = socket.create_connection((self.address, PORT), timeout=timeout)
        self.sock.settimeout(0.05)

    def close(self):
        if self.sock:
            try:
                self.sock.close()
            except OSError:
                pass
        self.sock = None

    def send(self, data):
        self.sock.sendall(data)

    def query(self):
        self.send(packet(4, 3, struct.pack("<i", 1)))

    def pump(self):
        """Read what has arrived; False if the game went away."""
        try:
            chunk = self.sock.recv(65536)
            if not chunk:
                return False
            self.buf += chunk
        except socket.timeout:
            pass
        except OSError:
            return False
        while len(self.buf) >= 28:
            client = struct.unpack_from("<i", self.buf, 0)[0]
            length, msg_id, _flags = struct.unpack_from("<iii", self.buf, 16)
            if length < 12 or length > 1 << 20:
                self.buf = b""
                break
            if len(self.buf) < 16 + length:
                break
            body = self.buf[28:16 + length]
            self.buf = self.buf[16 + length:]
            self._handle(client, msg_id, body)
        return True

    def _handle(self, client, msg_id, body):
        if client == 5 and msg_id == 1 and len(body) >= 12:
            host, state, app = struct.unpack_from("<iii", body)
            if state != self.state:
                self.log("%s: %s" % (self.address, STATES[state] if 0 <= state < len(STATES) else state))
            self.state = state
        elif client == 0 and msg_id == 4:
            self.acked = True
            self.log("%s has the egg" % self.address)
        elif client == 5:
            ints = struct.unpack_from("<%di" % (len(body) // 4), body) if len(body) >= 4 else ()
            self.on_event(self, EVENTS.get(msg_id, "message %d" % msg_id), ints)


class Race:
    """A race across pods: wait for their games, send the egg, launch them
    together, follow it, and stop it at its length or when told to.
    Everything the pods report goes to on_event(pod, name, ints); the
    phases to on_phase(name). The race goes on without a `spare` address
    whose game is lost once it runs."""

    def __init__(self, addresses, egg, length, on_event=None, on_phase=None, log=None, spare=()):
        self.log = log or (lambda msg: None)
        self.pods = [Pod(a, on_event, self.log) for a in addresses]
        self.spare = set(spare)
        self.egg = egg
        self.length = length
        self.on_phase = on_phase or (lambda name: None)
        self.stop_flag = False
        self.running_since = None
        self.error = None

    def stop(self):
        self.stop_flag = True

    def run(self, connect_wait=90, load_wait=180):
        start = time.time()
        pending = list(self.pods)
        self.on_phase("connecting")
        while pending and not self.stop_flag:
            if time.time() - start > connect_wait:
                self.error = "no game answered at " + ", ".join(p.address for p in pending)
                self.log(self.error)
                return False
            for p in list(pending):
                try:
                    p.connect()
                    pending.remove(p)
                    self.log("connected to %s" % p.address)
                except OSError:
                    pass
            time.sleep(0.5)
        eggs = egg_packets(self.egg)
        sent, launched, last_query = {}, False, 0
        loading_since = time.time()
        self.on_phase("loading")
        try:
            while not self.stop_flag:
                now = time.time()
                if now - last_query > 0.5:
                    for p in self.pods:
                        try:
                            p.query()
                        except OSError:
                            pass            # (its pump finds it gone)
                    last_query = now
                for p in list(self.pods):
                    if not p.pump():
                        if self.running_since and p.address in self.spare:
                            self.log("the game at %s went away: on without it" % p.address)
                            p.close()
                            self.pods.remove(p)
                            continue
                        self.error = "the game at %s went away" % p.address
                        self.log(self.error)
                        return False
                    if p.state == WAITING_EGG and not p.acked and now - sent.get(p.address, 0) > 5:
                        for e in eggs:
                            p.send(e)
                        sent[p.address] = now
                        self.log("egg sent to %s" % p.address)
                if not launched:
                    if all(p.state == WAITING_LAUNCH for p in self.pods):
                        for p in self.pods:
                            p.send(packet(4, 5))
                        launched = True
                        self.on_phase("launching")
                        self.log("run")
                    elif now - loading_since > load_wait:
                        self.error = "the games did not finish loading"
                        self.log(self.error)
                        return False
                if self.running_since is None and all(p.state == RUNNING for p in self.pods):
                    self.running_since = now
                    self.on_phase("running")
                    self.log("the race is on")
                if self.running_since and self.length and now - self.running_since > self.length + 3:
                    self.log("its length is up")
                    break
                if self.running_since and any(p.state not in (RUNNING, None) for p in self.pods) and \
                        now - self.running_since > 5:
                    self.log("a game left the race (%s)" % ", ".join(str(p.state) for p in self.pods))
                    break
            return True
        finally:
            for p in self.pods:
                try:
                    p.send(packet(4, 6, struct.pack("<i", 0)))
                except OSError:
                    pass
            # the final scores come as the games stop
            t = time.time()
            while time.time() - t < 3:
                for p in self.pods:
                    if p.sock:
                        p.pump()
            for p in self.pods:
                p.close()
            self.on_phase("ended")
