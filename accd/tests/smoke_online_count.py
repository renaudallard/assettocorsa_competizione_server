#!/usr/bin/env python3
"""
Smoke test: the console says how many clients are online after a driver
leaves, as after one joins ("N client(s) online"), so a log reader
counting drivers by it sees the count go down, and says nothing when a
connection without a car ends. It names the session it waits in at the
start and once the last driver left. Invoked from `make test`. Exits 0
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

DRIVERS = ["S76561199000000301", "S76561199000000302"]
PASSWORD = "secret"


def online_counts(path):
    with open(path, errors="replace") as f:
        return [
            line.split()[-3] for line in f if line.rstrip().endswith("client(s) online")
        ]


def phases(path):
    with open(path, errors="replace") as f:
        return [line.strip() for line in f if line.startswith("Detected sessionPhase")]


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    accd_bin = os.path.join(os.path.dirname(script_dir), "accd")
    if not os.access(accd_bin, os.X_OK):
        fail(f"accd binary not found at {accd_bin}")

    with tempfile.TemporaryDirectory(prefix="accd-online-") as tmp:
        write_cfg(tmp)
        with open(os.path.join(tmp, "settings.json"), "w") as f:
            json.dump({"serverName": "smoke", "password": PASSWORD}, f)
        log_path = os.path.join(tmp, "out.log")
        with open(log_path, "w") as log:
            proc = subprocess.Popen(
                [accd_bin, tmp],
                stdout=log,
                stderr=subprocess.STDOUT,
                start_new_session=True,
            )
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

            clients = []
            for steam in DRIVERS:
                cl = Client(steam, GT3, password=PASSWORD)
                cl.car_id()
                clients.append(cl)
            socket.create_connection(("127.0.0.1", TCP_PORT), timeout=1).close()
            time.sleep(0.3)
            for cl in clients:
                cl.close()
                time.sleep(0.3)
        finally:
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                proc.wait(timeout=2)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()

        counts = online_counts(log_path)
        if counts != ["1", "2", "1", "0"]:
            fail(f"clients online went {counts}, expected 1, 2, then 1, 0 as they left")
        waits = [
            line for line in phases(log_path) if "-> <waiting for drivers>" in line
        ]
        if waits != [
            "Detected sessionPhase <waiting for drivers> -> <waiting for drivers> (Practice)",
            "Detected sessionPhase <pre session> -> <waiting for drivers> (Practice)",
        ]:
            fail(f"the console names the waiting sessions as {waits}")
    print("PASS: the console counts clients online down as they leave")


if __name__ == "__main__":
    main()
