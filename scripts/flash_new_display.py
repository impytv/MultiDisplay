#!/usr/bin/env python3
"""Make a new (or given-away) display ready: erase it whole, then write the
firmware and the coastline data, and check it starts.

Run from the repository with the ESP-IDF environment loaded
(. $HOME/esp/esp-idf/export.sh):

    python3 scripts/flash_new_display.py [--port /dev/ttyACM0] [--yes]

It waits for the board on USB. A board whose own firmware doesn't keep the
USB port up must be put in download mode by hand: hold BOOT, press and
release RESET, let go of BOOT. Erasing takes the old firmware and every
setting (WiFi, passwords) away, so it asks first unless --yes.
"""

import argparse
import glob
import os
import re
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
WAIT_S = 600


def say(msg):
    print(msg, flush=True)


def ports():
    return sorted(glob.glob("/dev/ttyACM*") + glob.glob("/dev/ttyUSB*"))


def esptool(port, *args, before="default_reset", after="no_reset"):
    """esptool's output, or "" if it failed."""
    cmd = ["esptool.py", "-p", port, "--before", before, "--after", after, "--connect-attempts", "2", *args]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return r.stdout + r.stderr if r.returncode == 0 else ""


def find_chip(port_arg):
    """(port, chip text, MAC, flash size) once a board answers."""
    shown = False
    end = time.time() + WAIT_S
    while time.time() < end:
        for port in [port_arg] if port_arg else ports():
            if not os.path.exists(port):
                continue
            for before in ("default_reset", "no_reset"):
                out = esptool(port, "flash_id", before=before)
                chip = re.search(r"Chip is (.+)", out)
                if chip:
                    mac = re.search(r"MAC: ([0-9a-f:]+)", out)
                    size = re.search(r"Detected flash size: (\S+)", out)
                    return port, chip.group(1), mac.group(1) if mac else "", size.group(1) if size else "?"
        if not shown:
            say("Venter på skjermen på USB. Bruk kortets egen USB-port (Espressif 303a:1001), ikke den med "
                "CH343-brikken, som ikke sender data. Kommer den ikke: hold BOOT mens du setter i kabelen.")
            shown = True
        time.sleep(1)
    sys.exit("Fant ingen skjerm på USB.")


def wait_port(port, seconds=30):
    """The board goes off USB for a moment after each write (it restarts)."""
    end = time.time() + seconds
    while not os.path.exists(port) and time.time() < end:
        time.sleep(0.2)
    time.sleep(1)


def idf(port, target):
    say(f"idf.py {target} ...")
    env = dict(os.environ, ESPPORT=port)  # coast-flash's own target reads the port from here
    for attempt in (1, 2):
        wait_port(port)
        r = subprocess.run(["idf.py", "-p", port, target], cwd=ROOT, capture_output=True, text=True, env=env)
        if r.returncode == 0:
            return
        if attempt == 1:
            say(f"idf.py {target} feilet, prøver igjen ...")
    sys.stderr.write(r.stdout[-3000:] + r.stderr[-3000:])
    sys.exit(f"idf.py {target} feilet.")


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", help="the serial port (default: the first that answers)")
    ap.add_argument("--yes", action="store_true", help="erase without asking")
    a = ap.parse_args()
    if subprocess.run(["which", "idf.py"], capture_output=True).returncode != 0:
        sys.exit("Last ESP-IDF først: . $HOME/esp/esp-idf/export.sh")

    port, chip, mac, size = find_chip(a.port)
    say(f"{port}: {chip}, MAC {mac}, flash {size}")
    if not chip.startswith("ESP32-S3"):
        sys.exit("Ikke en ESP32-S3: ikke en Værtavla-skjerm.")
    if size != "16MB":
        sys.exit(f"Flashen er {size}, ikke 16MB.")
    if not a.yes and input("Slette alt på den (fastvare og innstillinger)? [j/N] ").strip().lower() not in ("j", "ja", "y"):
        sys.exit("Avbrutt.")

    idf(port, "erase-flash")
    idf(port, "flash")
    idf(port, "coast-flash")

    # Started, or still in download mode (BOOT held, or a board that won't
    # leave it on a reset over USB)?
    esptool(port, "chip_id", before="no_reset", after="hard_reset")
    time.sleep(3)
    still = any(esptool(p, "chip_id", before="no_reset") for p in ports())
    # The setup network is named from the WiFi access point's MAC, the
    # chip's own plus one.
    ssid = f"Værtavla-{(int(mac.replace(':', ''), 16) + 1) & 0xFFFF:04X}" if mac else "Værtavla-...."
    if still:
        say("Skrevet, men den venter fortsatt i nedlastingsmodus: slipp BOOT og trykk RESET (eller ta ut og sett i USB).")
    say(f"Ferdig. Skjermen starter i oppsett: koble til WiFi «{ssid}» og åpne http://192.168.4.1/ .")


if __name__ == "__main__":
    main()
