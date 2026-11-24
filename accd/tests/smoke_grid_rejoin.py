#!/usr/bin/env python3
"""
Smoke test: a driver coming back to their car does not share a grid
slot with a driver who joined while they were away.

A keeper joins and holds grid slot 0, driver A joins on slot 1 and
leaves. Driver B joins and is given the next free slot, which is A's
old one since departed cars are not on the live grid. When A comes
back to the same car, the slot it kept is taken, so A must be moved.
Invoked from `make test`. Exits 0 on success, non-zero on any failure.
"""

import os
import re
import signal
import socket
import subprocess
import tempfile
import time

from smoke_duplicate_handshake import Client
from smoke_handshake import TCP_PORT, fail, write_cfg

KEEPER = "S76561199000000401"
DRIVER_A = "S76561199000000402"
DRIVER_B = "S76561199000000403"
GT3 = 35


def grid(log_path):
    """Last grid slot the log gave each car id."""
    slots = {}
    with open(log_path, errors="replace") as f:
        for m in re.finditer(r"^\s*Car (\d+) Pos (\d+)$", f.read(), re.MULTILINE):
            slots[int(m.group(1))] = int(m.group(2))
    return slots


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    accd_bin = os.path.join(os.path.dirname(script_dir), "accd")
    if not os.access(accd_bin, os.X_OK):
        fail(f"accd binary not found at {accd_bin}")

    with tempfile.TemporaryDirectory(prefix="accd-grid-") as tmp:
        write_cfg(tmp)
        log_path = os.path.join(tmp, "server.log")
        with open(log_path, "wb") as log:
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

            keeper = Client(KEEPER, GT3, password="", race_number=1)
            clients.append(keeper)
            keeper.car_id()
            a = Client(DRIVER_A, GT3, password="", race_number=2)
            a_car = a.car_id()
            a.close()
            keeper.pump(0.5)
            b = Client(DRIVER_B, GT3, password="", race_number=3)
            clients.append(b)
            b_car = b.car_id()
            a = Client(DRIVER_A, GT3, password="", race_number=2)
            clients.append(a)
            if a.car_id() != a_car:
                fail(f"returning driver got car {a.car_id()}, not {a_car}")
            keeper.pump(0.3)

            slots = grid(log_path)
            if a_car not in slots or b_car not in slots:
                fail(f"no grid line for car {a_car} or {b_car}: {slots}")
            if slots[a_car] == slots[b_car]:
                fail(f"cars {a_car} and {b_car} share grid slot {slots[a_car]}")
            if proc.poll() is not None:
                fail(f"accd exited with status {proc.returncode}")
        finally:
            for cl in clients:
                cl.close()
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                proc.wait(timeout=2)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                proc.wait()
        print("PASS: a returning driver does not share a grid slot")


if __name__ == "__main__":
    main()
