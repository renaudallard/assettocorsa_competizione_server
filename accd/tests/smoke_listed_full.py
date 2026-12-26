#!/usr/bin/env python3
"""
Smoke test: a driver listed in entrylist.json gets in past maxCarSlots,
but not past the pit boxes of the track (two on oval), and one who was
on the server gets back in. Invoked from `make test`. Exits 0 on
success, non-zero on any failure.
"""

import json
import os
import signal
import socket
import subprocess
import tempfile
import time

from smoke_duplicate_handshake import GT3, REJECT_FULL, Client
from smoke_handshake import TCP_PORT, fail, write_cfg

FILLERS = [f"S765611990000{n:05d}" for n in range(64)]
LISTED = ["S76561199000000401", "S76561199000000402"]
UNLISTED = ["S76561199000000403", "S76561199000000404"]
PASSWORD = "secret"


def refused(steam, what):
    cl = Client(steam, GT3, password=PASSWORD)
    code = cl.reject_code()
    cl.close()
    if code != REJECT_FULL:
        fail(f"{what}: reject code {code}, expected {REJECT_FULL}")


def check(accd_bin, fillers):
    with tempfile.TemporaryDirectory(prefix="accd-listed-full-") as tmp:
        write_cfg(tmp)
        event_path = os.path.join(tmp, "event.json")
        with open(event_path) as f:
            event = json.load(f)
        event["track"] = "oval"
        with open(event_path, "w") as f:
            json.dump(event, f)
        with open(os.path.join(tmp, "settings.json"), "w") as f:
            json.dump(
                {"serverName": "smoke", "password": PASSWORD, "maxCarSlots": 1}, f
            )
        entries = [
            {"drivers": [{"playerID": steam}], "raceNumber": -1, "forcedCarModel": -1}
            for steam in FILLERS[:fillers] + LISTED
        ]
        with open(os.path.join(tmp, "entrylist.json"), "w") as f:
            json.dump({"entries": entries, "forceEntryList": 0}, f)
        proc = subprocess.Popen(
            [accd_bin, tmp],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
            start_new_session=True,
        )
        clients = []
        try:
            deadline = time.monotonic() + 3.0
            while time.monotonic() < deadline:
                try:
                    with socket.create_connection(("127.0.0.1", TCP_PORT), timeout=0.2):
                        break
                except OSError:
                    time.sleep(0.05)
            else:
                fail(f"accd did not listen on {TCP_PORT} within 3s")

            first = Client(UNLISTED[0], GT3, password=PASSWORD)
            clients.append(first)
            first.car_id()
            refused(UNLISTED[1], "unlisted driver past maxCarSlots")
            listed = Client(LISTED[0], GT3, password=PASSWORD)
            clients.append(listed)
            listed.car_id()
            refused(LISTED[1], "listed driver past the pit boxes")

            # Back in the same car, over the connection still open.
            back = Client(LISTED[0], GT3, password=PASSWORD)
            clients.append(back)
            back.car_id()
        finally:
            for cl in clients:
                cl.close()
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                proc.wait(timeout=2)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    accd_bin = os.path.join(os.path.dirname(script_dir), "accd")
    if not os.access(accd_bin, os.X_OK):
        fail(f"accd binary not found at {accd_bin}")

    check(accd_bin, 0)
    # More entries than car slots: the last ones count all the same.
    check(accd_bin, len(FILLERS))
    print("PASS: a listed driver gets in past maxCarSlots, not past the pit boxes")


if __name__ == "__main__":
    main()
