#!/usr/bin/env python3
"""
Smoke test: with forceEntryList 0, a driver listed in entrylist.json
whose entry names no driverCategory races in the cup of the category
they joined with (Platinum: Pro), as an unlisted driver does, not in
Bronze's (Am). An entry with overrideDriverInfo sets the category
itself. Invoked from `make test`. Exits 0 on success, non-zero on any
failure.
"""

import json
import os
import re
import signal
import socket
import subprocess
import tempfile
import time

import smoke_duplicate_handshake
from smoke_duplicate_handshake import GT3, Client
from smoke_handshake import TCP_PORT, fail, write_cfg

LISTED = "S76561199000000301"
UNLISTED = "S76561199000000302"
OVERRIDDEN = "S76561199000000303"
PASSWORD = "secret"
PLATINUM = 3
PRO = 0
BRONZE = 0
AM = 2

build_driver_info = smoke_duplicate_handshake.build_driver_info


def platinum_driver_info(**kwargs):
    """The fake client's DriverInfo of a Platinum driver, as a game sends
    it. Byte 16 of its block, another value in a game's, says Bronze."""
    return build_driver_info(**kwargs, category=PLATINUM)


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    accd_bin = os.path.join(os.path.dirname(script_dir), "accd")
    if not os.access(accd_bin, os.X_OK):
        fail(f"accd binary not found at {accd_bin}")

    smoke_duplicate_handshake.build_driver_info = platinum_driver_info

    with tempfile.TemporaryDirectory(prefix="accd-listed-cup-") as tmp:
        write_cfg(tmp)
        with open(os.path.join(tmp, "settings.json"), "w") as f:
            json.dump({"serverName": "smoke", "password": PASSWORD}, f)
        entries = [
            {"drivers": [{"playerID": LISTED}], "raceNumber": -1, "forcedCarModel": -1},
            {
                "drivers": [{"playerID": OVERRIDDEN, "driverCategory": BRONZE}],
                "raceNumber": -1,
                "forcedCarModel": -1,
                "overrideDriverInfo": 1,
            },
        ]
        with open(os.path.join(tmp, "entrylist.json"), "w") as f:
            json.dump({"entries": entries, "forceEntryList": 0}, f)
        log_path = os.path.join(tmp, "out.log")
        with open(log_path, "w") as log:
            proc = subprocess.Popen(
                [accd_bin, tmp],
                stdout=log,
                stderr=subprocess.STDOUT,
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

            for steam in [LISTED, UNLISTED, OVERRIDDEN]:
                cl = Client(steam, GT3, password=PASSWORD)
                clients.append(cl)
                cl.car_id()
            time.sleep(0.3)
        finally:
            for cl in clients:
                cl.close()
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                proc.wait(timeout=2)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()

        with open(log_path, errors="replace") as f:
            cups = [
                int(m)
                for m in re.findall(r"handshake accepted: .* cup=(\d+)", f.read())
            ]
        if cups != [PRO, PRO, AM]:
            fail(
                f"Platinum drivers, listed, unlisted and overridden to Bronze, "
                f"got cups {cups}, expected {[PRO, PRO, AM]}"
            )
    print("PASS: a listed driver races in the cup of their own category")


if __name__ == "__main__":
    main()
