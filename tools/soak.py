#!/usr/bin/env python3
"""Soak test: sample `su` and uptime every minute, for N minutes.

    python tools/soak.py 12

Useful after touching the exploit or the daemon: any kernel instability usually
shows up as a dropped su or a reboot (uptime reset) during the run.
"""

import sys
import time

import wlz


def main():
    minutes = int(sys.argv[1]) if len(sys.argv) > 1 else 12
    start = time.time()
    while time.time() - start < minutes * 60:
        uptime = wlz.sh("cat /proc/uptime").split()
        uid = wlz.sh("%s -c 'id -u' 2>/dev/null" % wlz.SU)
        print("%s up=%s su=%s" % (time.strftime("%H:%M:%S"), uptime[0] if uptime else "?",
                                  uid or "-"), flush=True)
        time.sleep(60)
    print("soak done")


if __name__ == "__main__":
    main()