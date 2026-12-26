#!/usr/bin/env python3
"""
Smoke test: a server name longer than 64 bytes reaches a joining
client whole in the welcome, as the exe sends it, not cut short.
Invoked from `make test`. Exits 0 on success, non-zero on any failure.
"""

import json
import os
import signal
import socket
import subprocess
import tempfile
import time

from fake_client import Reader
from smoke_handshake import TCP_PORT, build_handshake, fail, recv_framed, write_cfg

NAME = (
    "Community | Spa #2 | GT3 | LFM BoP | banlist, rankings and leaderboards, "
    "reports, check out https://example.org | Zürich – über"
)


def main():
    script_dir = os.path.dirname(os.path.abspath(__file__))
    accd_bin = os.path.join(os.path.dirname(script_dir), "accd")
    if not os.access(accd_bin, os.X_OK):
        fail(f"accd binary not found at {accd_bin}")

    with tempfile.TemporaryDirectory(prefix="accd-server-name-") as tmp:
        write_cfg(tmp)
        with open(os.path.join(tmp, "settings.json"), "w", encoding="utf-8") as f:
            json.dump({"serverName": NAME, "password": ""}, f, ensure_ascii=False)
        proc = subprocess.Popen(
            [accd_bin, tmp],
            stdout=subprocess.DEVNULL,
            stderr=subprocess.DEVNULL,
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

            sock = socket.create_connection(("127.0.0.1", TCP_PORT), timeout=3.0)
            sock.sendall(build_handshake())
            body = recv_framed(sock)
            sock.close()

            if not body or body[0] != 0x0B:
                fail(f"no welcome (0x0b), got {body[:1].hex()}")
            r = Reader(body)
            r.u8()  # msg id
            r.u16()  # udp port
            r.u8()  # pad
            r.u16()  # conn id
            r.u32()  # car index
            name = r.ksstr()
            if name != NAME:
                fail(
                    f"server name {name!r} ({len(name)}), expected all {len(NAME)} characters"
                )
            print(f"PASS: server name of {len(NAME.encode())} B arrives whole")
            return 0
        finally:
            try:
                os.killpg(proc.pid, signal.SIGTERM)
                proc.wait(timeout=2)
            except (ProcessLookupError, subprocess.TimeoutExpired):
                os.killpg(proc.pid, signal.SIGKILL)
                proc.wait()


if __name__ == "__main__":
    raise SystemExit(main())
