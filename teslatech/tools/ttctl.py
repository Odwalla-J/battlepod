"""ttctl: drive TeslaTech pods from a command line - the console's part of
the protocol, for testing the pods before the console exists.

    python -m teslatech.tools.ttctl list
    python -m teslatech.tools.ttctl select rp4            (every pod; "none" for idle)
    python -m teslatech.tools.ttctl setup 1 Odwalla speck Blue Celtic
    python -m teslatech.tools.ttctl launch | ingame | reset
    python -m teslatech.tools.ttctl end 1 2 4 1520        (pod 1: 2nd of 4, score 1520)
    python -m teslatech.tools.ttctl identify|status|log|inputs [POD]
    python -m teslatech.tools.ttctl test POD bars|grid|white|off
    python -m teslatech.tools.ttctl number ADDRESS N      (set a pod's number)
    python -m teslatech.tools.ttctl service POD in|out

A POD is its number, or "all". Pods are found as the console finds them: a
"who" broadcast, and their beacons.
"""
import json
import sys
import time

from ..common import proto


def discover(wait=2.5):
    """{address: beacon} of every pod that answers."""
    s = proto.udp_socket(proto.BEACON_PORT)
    s.settimeout(0.2)
    q = proto.udp_socket()
    who = proto.pack({"t": "tt-who", "v": proto.PROTO, "beacon": proto.BEACON_PORT})
    found, end, last = {}, time.time() + wait, 0
    while time.time() < end:
        if time.time() - last > 1:
            try:
                q.sendto(who, ("255.255.255.255", proto.WHO_PORT))
            except OSError:                 # no network at all: this PC's own pod
                q.sendto(who, ("127.0.0.1", proto.WHO_PORT))
            last = time.time()
        try:
            data, (ip, _) = s.recvfrom(65536)
        except OSError:
            continue
        m = proto.unpack(data)
        if m and m.get("t") == "tt-pod":
            found[ip] = m
    # one PC seen at its own address and at 127.0.0.1 is one pod
    if len(found) > 1:
        for ip in [a for a in found if a.startswith("127.")]:
            if any(found[o]["name"] == found[ip]["name"] for o in found if o != ip):
                del found[ip]
    return found


def targets(pods, which):
    if which in (None, "all"):
        return list(pods.items())
    out = [(ip, b) for ip, b in pods.items() if str(b.get("num")) == str(which) or ip == which]
    if not out:
        sys.exit("no pod %s" % which)
    return out


def main(argv):
    if not argv:
        sys.exit(__doc__)
    cmd, rest = argv[0], argv[1:]
    if cmd == "number":
        print(proto.call(rest[0], "/config", {"number": int(rest[1])}))
        return
    pods = discover()
    if cmd == "list":
        for ip, b in sorted(pods.items(), key=lambda kv: kv[1].get("num") or 9):
            h = b.get("health") or {}
            print("pod %-2s %-15s %-12s %-10s %-10s %s%s" % (
                b.get("num") or "-", ip, b.get("name"), b.get("state"), b.get("game") or "-",
                b.get("pilot") or "", ("  ! " + "; ".join(h["warnings"])) if h.get("warnings") else ""))
        if not pods:
            print("no pods answered")
        return
    simple = {"launch": "/launch", "ingame": "/ingame", "reset": "/reset"}
    if cmd == "select":
        body = {"game": None if rest[0] == "none" else rest[0]}
        for ip, b in targets(pods, "all"):
            print(b.get("num"), proto.call(ip, "/select", body))
    elif cmd in simple:
        for ip, b in targets(pods, rest[0] if rest else "all"):
            print(b.get("num"), proto.call(ip, simple[cmd], {}))
    elif cmd == "setup":
        pod, pilot = rest[0], rest[1] if len(rest) > 1 else None
        seat = {"pilot": pilot, "vehicle": rest[2] if len(rest) > 2 else "",
                "colour": rest[3] if len(rest) > 3 else "", "badge": rest[4] if len(rest) > 4 else ""} if pilot else None
        for ip, b in targets(pods, pod):
            print(b.get("num"), proto.call(ip, "/setup", {"game": b.get("game"), "seat": seat}))
    elif cmd == "end":
        for ip, b in targets(pods, rest[0]):
            print(b.get("num"), proto.call(ip, "/end", {"place": int(rest[1]), "of": int(rest[2]),
                                                       "score": int(rest[3])}))
    elif cmd == "test":
        for ip, b in targets(pods, rest[0]):
            print(b.get("num"), proto.call(ip, "/test", {"pattern": rest[1]}))
    elif cmd == "service":
        for ip, b in targets(pods, rest[0]):
            print(b.get("num"), proto.call(ip, "/service", {"in": rest[1] == "in"}))
    elif cmd == "identify":
        for ip, b in targets(pods, rest[0] if rest else "all"):
            print(b.get("num"), proto.call(ip, "/identify", {"seconds": 8}))
    elif cmd in ("status", "inputs"):
        for ip, b in targets(pods, rest[0] if rest else "all"):
            print(json.dumps(proto.call(ip, "/" + cmd), indent=1))
    elif cmd == "log":
        for ip, b in targets(pods, rest[0] if rest else "all"):
            print("\n".join(proto.call(ip, "/log?n=40")["lines"]))
    else:
        sys.exit("no such command: %s" % cmd)


if __name__ == "__main__":
    main(sys.argv[1:])
