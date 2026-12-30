#!/usr/bin/env python3
"""The Astro's console on the USB cable: macOS's shell.   console.py [--log FILE] | console.py --reset

Ctrl-] ends this program, and the Astro goes on. --reset restarts the Astro at once, without warning macOS.
The Astro restarts by itself 15 minutes after the last key."""
import os
import select
import sys
import termios
import time
import tty

PORT = "/dev/astrocrisp"  # 70-astrocrisp.rules


def main() -> int:
    if len(sys.argv) > 1 and sys.argv[1] not in ("--log", "--reset"):
        print(__doc__)
        return 1
    while not os.path.exists(PORT):
        print("waiting for the Astro ...", end="\r", flush=True)
        time.sleep(0.2)
    port = os.open(PORT, os.O_RDWR | os.O_NOCTTY)
    tty.setraw(port)
    if sys.argv[1:] == ["--reset"]:
        try:
            termios.tcsendbreak(port, 0)
        except termios.error:
            pass  # the board is gone before the break has ended
        return 0
    log = open(sys.argv[2], "ab", buffering=0) if len(sys.argv) > 2 else None
    keys, screen = sys.stdin.fileno(), sys.stdout.fileno()
    before = termios.tcgetattr(keys) if os.isatty(keys) else None
    print("Connected. Ctrl-] ends.")
    try:
        if before:
            tty.setraw(keys)
        while True:
            for ready in select.select([port, keys], [], [])[0]:
                data = os.read(ready, 4096)
                if ready == port:
                    if not data:
                        raise OSError
                    os.write(screen, data)
                    if log:
                        log.write(data)
                elif not data or b"\x1d" in data:
                    return 0
                else:
                    os.write(port, data)
    except OSError:
        print("\r\nThe Astro has gone.\r")
        return 0
    finally:
        if before:
            termios.tcsetattr(keys, termios.TCSADRAIN, before)


sys.exit(main())
