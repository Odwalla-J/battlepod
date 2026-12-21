"""How TeslaTech's machines talk, on the centre's own network.

    UDP 5298  pod -> console (broadcast, and to the console once known):
              the pod's beacon, every 2 s and at once on any change -
              {"t": "tt-pod", "v": 1, "num", "name", "version", "port",
               "state", "game", "service", "pilot", "health": {...}}
    UDP 5297  console -> pods (broadcast): {"t": "tt-who", "port"} - pods
              answer at once, and it is how a pod learns the console's
              address with nothing typed in
    TCP 8895  each pod's commands, HTTP with JSON bodies (pod/main.py)

The launcher's pod agent uses 5198/5197/8795, so both can run on one PC
while TeslaTech is being built. Only addresses on the centre's own network
(private, loopback, link-local) are listened to.
"""
import ipaddress
import json
import socket
import urllib.error
import urllib.request

PROTO = 1
BEACON_PORT = 5298
WHO_PORT = 5297
POD_PORT = 8895
CONSOLE_PORT = 8896
# A centre has up to 16 pods (the system's limit; Firestorm's console also
# takes 16 players). How many this one has is the console's setting
# [centre] pods, 4 by default.
MAX_PODS = 16
BEACON_EVERY = 2.0
OFFLINE_AFTER = 6.0

# Pod states, in the order a match goes through them.
IDLE, SELECTED, SETUP, LAUNCHING, INGAME, ENDED = "idle", "selected", "setup", "launching", "ingame", "ended"
STATES = (IDLE, SELECTED, SETUP, LAUNCHING, INGAME, ENDED)


def lan(ip):
    """An address on the centre's own network, or this PC."""
    try:
        a = ipaddress.ip_address(ip)
    except ValueError:
        return False
    return a.is_private or a.is_loopback or a.is_link_local


def own_ip():
    """This PC's address on the centre's network (the one a route out uses)."""
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    try:
        s.connect(("10.255.255.255", 1))
        return s.getsockname()[0]
    except OSError:
        return "127.0.0.1"
    finally:
        s.close()


def udp_socket(port=0, broadcast=True):
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    if broadcast:
        s.setsockopt(socket.SOL_SOCKET, socket.SO_BROADCAST, 1)
    if port:
        s.bind(("", port))
    return s


def pack(msg):
    return json.dumps(msg, separators=(",", ":")).encode("utf-8")


def unpack(data):
    try:
        m = json.loads(data.decode("utf-8"))
        return m if isinstance(m, dict) else None
    except (ValueError, UnicodeDecodeError):
        return None


def call(host, path, body=None, port=POD_PORT, timeout=3.0):
    """A pod command: GET without a body, POST with one. Returns the JSON
    answer; raises OSError if the pod does not answer, ValueError with its
    message if it refuses."""
    url = "http://%s:%d%s" % (host, port, path)
    data = None if body is None else json.dumps(body).encode("utf-8")
    req = urllib.request.Request(url, data=data, method="GET" if body is None else "POST",
                                 headers={"Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(req, timeout=timeout) as r:
            return json.loads(r.read().decode("utf-8") or "{}")
    except urllib.error.HTTPError as e:
        try:
            msg = json.loads(e.read().decode("utf-8")).get("error")
        except ValueError:
            msg = None
        raise ValueError(msg or "HTTP %d" % e.code)
