"""conctl.py - talk to the console's own state and actions (the shim's conapi.c, on the console's
control port, 127.0.0.1:9101).

  python conctl.py state              the pods, the setup's players, the mission's options (JSON)
  python conctl.py new [PRINT REVIEW] a new setup (print the battle report: 1)
  python conctl.py add SLOT MECH SKIN DECAL MECHNAME|PILOT
  python conctl.py load | launch
  python conctl.py progress 3|5       loading (3) / launching (5): 0 going on, < 0 failed, > 0 done
  python conctl.py order POD ORDER    0 terminate, 1 end mission, 100 launch, 101 shut down, 102 reboot
  python conctl.py param ID VALUE     a mission option (NetParams.h)
  python conctl.py map N              the map

The answer is printed (state: pretty JSON). Port: CONCTL_PORT (default 9101).
"""
import json
import os
import socket
import sys


def ask(cmd, port=None, timeout=5.0):
    port = port or int(os.environ.get('CONCTL_PORT', '9101'))
    s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
    s.settimeout(timeout)
    try:
        s.sendto(('con ' + cmd).encode('latin-1'), ('127.0.0.1', port))
        while True:
            data, _ = s.recvfrom(65535)
            text = data.decode('latin-1')
            if text.startswith('game ') or text.startswith('rio '):
                continue        # (the board's traffic, for whoever spoke last)
            return text
    finally:
        s.close()


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 1
    cmd = ' '.join(sys.argv[1:])
    try:
        r = ask(cmd)
    except socket.timeout:
        print('no answer (is the console running, with the shim?)')
        return 2
    if r.startswith('{'):
        print(json.dumps(json.loads(r), indent=1))
    else:
        print(r)
    return 0


if __name__ == '__main__':
    sys.exit(main())
