#!/usr/bin/env python3
"""
Smoke test: frames behind a kick must not run on the kicked connection.

An admin kicks their own car and sends a new handshake with another
Steam ID in the same write. The handshake must not take a car on the
connection that is going away, so the kicked car is freed and the next
driver still gets a welcome. Invoked from `make test`. Exits 0 on
success, non-zero on any failure.
"""

import json
import os
import re
import signal
import socket
import struct
import subprocess
import tempfile
import time

from fake_client import build_car_info, build_driver_info, wstr_a
from smoke_handshake import ACCD_PROTOCOL_VERSION, TCP_PORT, fail, write_cfg

SECRET = "smoke-kick-secret"


def handshake(steam):
    body = bytes([0x09]) + struct.pack("<H", ACCD_PROTOCOL_VERSION)
    body += wstr_a("") + build_driver_info(steam=steam) + bytes(8)
    body += build_car_info()
    return struct.pack("<H", len(body)) + body


def chat(text):
    body = bytes([0x2A]) + wstr_a(text) + struct.pack("<i", 0)
    return struct.pack("<H", len(body)) + body


def first_msg(sock):
    """Message id of the first frame, or None if the server closed."""
    sock.settimeout(3.0)
    buf = b""
    try:
        while len(buf) < 3:
            chunk = sock.recv(4096)
            if not chunk:
                return None
            buf += chunk
    except (TimeoutError, ConnectionResetError):
        return None
    return buf[2]


def race_number(log_path):
    """Race number the server gave the only car joined so far."""
    with open(log_path, errors="replace") as f:
        m = re.search(r"handshake accepted: .* race#=(\d+)", f.read())
    if m is None:
        fail("no accepted handshake in the log")
    return int(m.group(1))


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    accd_bin = os.path.join(os.path.dirname(script_dir), "accd")
    if not os.access(accd_bin, os.X_OK):
        fail(f"accd binary not found at {accd_bin}")

    with tempfile.TemporaryDirectory(prefix="accd-kick-") as tmp:
        write_cfg(tmp)
        settings = os.path.join(tmp, "settings.json")
        with open(settings) as f:
            cfg = json.load(f)
        cfg["adminPassword"] = SECRET
        with open(settings, "w") as f:
            json.dump(cfg, f)

        log_path = os.path.join(tmp, "server.log")
        with open(log_path, "wb") as log:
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

            admin = socket.create_connection(("127.0.0.1", TCP_PORT), timeout=2)
            admin.sendall(handshake("S76561199000000301"))
            if first_msg(admin) != 0x0B:
                fail("admin driver got no welcome")
            time.sleep(0.3)
            num = race_number(log_path)
            admin.sendall(chat("/admin " + SECRET))
            time.sleep(1.2)
            admin.sendall(chat(f"/kick {num}") + handshake("S76561199000000302"))
            time.sleep(1.0)
            admin.close()
            time.sleep(0.5)

            with open(log_path, errors="replace") as f:
                text = f.read()
            if "S76561199000000302" in text:
                fail("handshake behind the kick ran on the kicked connection")

            late = socket.create_connection(("127.0.0.1", TCP_PORT), timeout=2)
            late.sendall(handshake("S76561199000000303"))
            got = first_msg(late)
            late.close()
            if got != 0x0B:
                fail("driver joining after the kick got no welcome")
            if proc.poll() is not None:
                fail(f"accd exited with status {proc.returncode}")
        finally:
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                proc.wait(timeout=2)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                try:
                    os.killpg(proc.pid, signal.SIGKILL)
                except ProcessLookupError:
                    pass
                proc.wait()
        print("PASS: frames behind a kick are dropped, the next driver joins")


if __name__ == "__main__":
    main()
