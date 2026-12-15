"""Red Planet 4.11's console, for pods running `rpl4opt -net 1501`.

The Tesla Console's protocol (its Munga.Net), over TCP to each pod's port
1501. Every message is a 16-byte packet header - client, game id, the
sending host, a timestamp - then the message: its length (header of 12
included), its id, flags, and its body; little-endian ints throughout.

    to a pod      StateQuery (application client 4, id 3: requesting host)
                  EggFile    (network manager 0, id 3: sequence, egg length,
                              this part's length, 1000 bytes of it - the egg
                              with every line ended by a NUL)
                  RunMission (4, id 5)     StopMission (4, id 6: exit code)
                  AbortMission (4, id 11: exit code)
    from a pod    StateResponse (console 5, id 1: host, state, application)
                  AcknowledgeEggFile (0, id 4), ReadyToRun (5, id 0),
                  VTVScored 2, VTVKilled 3, VTVBooster 4, VTVScoreUpdate 5,
                  VTVDamaged 6, EndMission 7

A pod's state: 0 initializing, 1 waiting for an egg, 2 loading, 3 waiting
for launch, 4 launching, 5 running, 6 ending, 7 stopping, 8 suspending,
9 resuming, 10 aborting, 11 creating. A race: the egg to every pod waiting
for one, RunMission to every pod waiting for launch, StopMission at its end.

The egg names each racer by its pod's address ([pilots] pilot=ADDRESS and
an [ADDRESS] section): each pod drives the racer at its own.
"""
import socket
import struct
import threading
import time

PORT = 1501
STATES = ["initializing", "waiting for egg", "loading", "waiting for launch", "launching",
          "running", "ending", "stopping", "suspending", "resuming", "aborting", "creating"]
CONSOLE_MSGS = {0: "ReadyToRun", 1: "StateResponse", 2: "VTVScored", 3: "VTVKilled", 4: "VTVBooster",
                5: "VTVScoreUpdate", 6: "VTVDamaged", 7: "EndMission"}


def packet(client, msg_id, body=b"", from_host=1):
    msg = struct.pack("<iii", 12 + len(body), msg_id, 0) + body
    return struct.pack("<iiii", client, 0, from_host, int(time.monotonic() * 1000) & 0x7FFFFFFF) + msg


def egg_packets(egg):
    """The egg as the console sent it: lines ended by NULs, 1000 bytes a part."""
    data = egg.replace("\r\n", "\0").replace("\n", "\0").encode("ascii", "replace")
    out = []
    for i in range(0, max(len(data), 1), 1000):
        part = data[i:i + 1000]
        out.append(packet(0, 3, struct.pack("<iii", i // 1000, len(data), len(part)) + part.ljust(1000, b"\0")))
    return out


class Pod:
    """One pod's console connection: its state and what it reports."""

    def __init__(self, address, log=print):
        self.address = address
        self.log = log
        self.sock = None
        self.state = None
        self.acked = False
        self.events = []
        self.buf = b""
        self.lock = threading.Lock()

    def connect(self, timeout=3.0):
        self.sock = socket.create_connection((self.address, PORT), timeout=timeout)
        self.sock.settimeout(0.2)
        self.log("rp4net: connected to %s" % self.address)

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
        """Read whatever has arrived; returns False if the pod went away."""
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
            self.handle(client, msg_id, body)
        return True

    def handle(self, client, msg_id, body):
        if client == 5 and msg_id == 1 and len(body) >= 12:
            host, state, app = struct.unpack_from("<iii", body)
            if state != self.state:
                self.log("rp4net: %s is %s" % (self.address, STATES[state] if 0 <= state < len(STATES) else state))
            self.state = state
        elif client == 0 and msg_id == 4:
            self.acked = True
            self.log("rp4net: %s has the egg" % self.address)
        elif client == 5:
            name = CONSOLE_MSGS.get(msg_id, "message %d" % msg_id)
            ints = struct.unpack_from("<%di" % (len(body) // 4), body) if len(body) >= 4 else ()
            with self.lock:
                self.events.append((time.time(), name, ints))
            if name not in ("VTVScoreUpdate",):
                self.log("rp4net: %s: %s %s" % (self.address, name, list(ints[:6])))


class Race:
    """A race across pods: connect, egg, launch, and stop."""

    def __init__(self, addresses, egg, log=print):
        self.pods = [Pod(a, log) for a in addresses]
        self.egg = egg
        self.log = log
        self.stop_flag = False
        self.running_since = None

    def run(self, length=None, connect_wait=60):
        start = time.time()
        pending = list(self.pods)
        while pending and time.time() - start < connect_wait and not self.stop_flag:
            for p in list(pending):
                try:
                    p.connect()
                    pending.remove(p)
                except OSError:
                    pass
            time.sleep(1)
        if pending:
            self.log("rp4net: no answer from %s" % ", ".join(p.address for p in pending))
            return False
        eggs = egg_packets(self.egg)
        sent = {}
        launched = set()
        last_query = 0
        while not self.stop_flag:
            now = time.time()
            if now - last_query > 0.5:
                for p in self.pods:
                    p.query()
                last_query = now
            for p in self.pods:
                if not p.pump():
                    self.log("rp4net: %s went away" % p.address)
                    return False
                if p.state == 1 and not p.acked and now - sent.get(p.address, 0) > 5:
                    for e in eggs:
                        p.send(e)
                    sent[p.address] = now
                    self.log("rp4net: egg sent to %s" % p.address)
                # Every pod launches together, once all wait for it.
            if all(p.state == 3 for p in self.pods) and not launched:
                for p in self.pods:
                    p.send(packet(4, 5))
                    launched.add(p.address)
                self.log("rp4net: run")
            if self.running_since is None and all(p.state == 5 for p in self.pods):
                self.running_since = now
                self.log("rp4net: the race is on")
            if self.running_since and length and now - self.running_since > length:
                self.stop()
            time.sleep(0.05)
        for p in self.pods:
            try:
                p.send(packet(4, 6, struct.pack("<i", 0)))
            except OSError:
                pass
        time.sleep(1)
        for p in self.pods:
            p.close()
        return True

    def stop(self):
        self.stop_flag = True
