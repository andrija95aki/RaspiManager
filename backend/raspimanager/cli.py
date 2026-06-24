"""Small command-line entrypoint for systemd units / ops.

Usage:
    python -m raspimanager.cli ap-up      # bring up captive AP if unprovisioned
    python -m raspimanager.cli ap-down     # tear down captive AP
    python -m raspimanager.cli status      # print device state as JSON
"""
from __future__ import annotations

import json
import sys

from . import state as state_mod
from .system import network


def _ap_up() -> int:
    st = state_mod.load()
    if st.provisioned:
        print("Device already provisioned; captive AP not needed.")
        return 0
    ok, ssid = network.start_ap()
    print(f"AP {'up' if ok else 'FAILED'}: {ssid}")
    return 0 if ok else 1


def _ap_down() -> int:
    network.stop_ap()
    print("AP down.")
    return 0


def main(argv: list[str] | None = None) -> int:
    argv = argv if argv is not None else sys.argv[1:]
    cmd = argv[0] if argv else "status"
    if cmd == "ap-up":
        return _ap_up()
    if cmd == "ap-down":
        return _ap_down()
    if cmd == "status":
        print(json.dumps(state_mod.load().public(), indent=2))
        return 0
    print(f"unknown command: {cmd}", file=sys.stderr)
    return 2


if __name__ == "__main__":
    raise SystemExit(main())
