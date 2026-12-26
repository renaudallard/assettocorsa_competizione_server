#!/usr/bin/env python3
"""
Smoke test: with forceEntryList 0, a driver listed in entrylist.json
without a number (raceNumber -1) drives under the number they chose,
not #65535; a listed number is kept, one past 999 too. Invoked from `make test`. Exits 0
on success, non-zero on any failure.
"""

import json
import os
import signal
import socket
import subprocess
import tempfile
import time

from smoke_duplicate_handshake import GT3, Client
from smoke_handshake import TCP_PORT, fail, write_cfg

UNNUMBERED = "S76561199000000201"
NUMBERED = "S76561199000000202"
HIGH = "S76561199000000203"
PASSWORD = "secret"


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    accd_bin = os.path.join(os.path.dirname(script_dir), "accd")
    if not os.access(accd_bin, os.X_OK):
        fail(f"accd binary not found at {accd_bin}")

    with tempfile.TemporaryDirectory(prefix="accd-listed-") as tmp:
        write_cfg(tmp)
        with open(os.path.join(tmp, "settings.json"), "w") as f:
            json.dump({"serverName": "smoke", "password": PASSWORD}, f)
        entries = [
            {
                "drivers": [{"playerID": UNNUMBERED}],
                "raceNumber": -1,
                "forcedCarModel": -1,
            },
            {
                "drivers": [{"playerID": NUMBERED}],
                "raceNumber": 42,
                "forcedCarModel": -1,
            },
            {
                "drivers": [{"playerID": HIGH}],
                "raceNumber": 1005,
                "forcedCarModel": -1,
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

            # The number a real client asks for is CarInfo's third u32,
            # where fake_client.build_car_info puts the car model: these
            # drivers ask for #35 (GT3).
            for steam in [UNNUMBERED, NUMBERED, HIGH]:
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
            numbers = [
                line.rsplit("#", 1)[1].strip()
                for line in f
                if "Creating new car connection" in line
            ]
        if numbers != [str(GT3), "42", "1005"]:
            fail(
                f"listed drivers got numbers {numbers}, expected their own {GT3}, then the listed 42 and 1005"
            )
    print("PASS: a listed driver without a number drives under their own")


if __name__ == "__main__":
    main()
