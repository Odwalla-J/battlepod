"""crawl.py [secs] - turn the pod's mech round, walk a curve, turn round again: every ground patch within sight
is drawn (its textures used, and dumped with [d3d11] texture_dump = 1). Over the shim's control port."""
import socket
import sys
import time

secs = float(sys.argv[1]) if len(sys.argv) > 1 else 50
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)


def axes(thr=0, sx=1):
    s.sendto(('axes %d 0 0 1 %d' % (thr, sx)).encode(), ('127.0.0.1', 9100))


t0 = time.time()
plan = [(0.0, 0, 30), (0.22, -80, 14), (0.75, 0, -30)]	# (share of the time, throttle (forward < 0), stick X)
for k, (at, thr, sx) in enumerate(plan):
    end = plan[k + 1][0] if k + 1 < len(plan) else 1.0
    while time.time() - t0 < end * secs:
        axes(thr, sx)				# held: sent again, the port's axes time out
        time.sleep(0.5)
axes()
s.sendto(b'axes off', ('127.0.0.1', 9100))
print('crawled %.0f s' % (time.time() - t0))
