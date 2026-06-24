"""Persistent device state — the single source of truth for the lifecycle.

`provisioned=False` → captive setup wizard.
`provisioned=True`  → authenticated dashboard.
"""
from __future__ import annotations

import json
import threading
from dataclasses import asdict, dataclass, field
from typing import Optional

from .config import settings

_lock = threading.Lock()


@dataclass
class DeviceState:
    provisioned: bool = False
    username: Optional[str] = None
    hostname: Optional[str] = None
    # argon2 hash of the dashboard/login password.
    password_hash: Optional[str] = None
    # How the Pi reaches the internet once provisioned: "lan" | "wifi".
    network_mode: Optional[str] = None
    wifi_ssid: Optional[str] = None

    def public(self) -> dict:
        """State safe to expose to the browser (no secrets)."""
        return {
            "provisioned": self.provisioned,
            "username": self.username,
            "hostname": self.hostname,
            "network_mode": self.network_mode,
            "wifi_ssid": self.wifi_ssid,
        }


def load() -> DeviceState:
    try:
        data = json.loads(settings.state_file.read_text())
    except (OSError, json.JSONDecodeError):
        return DeviceState()
    known = {f for f in DeviceState.__dataclass_fields__}
    return DeviceState(**{k: v for k, v in data.items() if k in known})


def save(state: DeviceState) -> None:
    with _lock:
        settings.state_dir.mkdir(parents=True, exist_ok=True)
        tmp = settings.state_file.with_suffix(".tmp")
        tmp.write_text(json.dumps(asdict(state), indent=2))
        tmp.replace(settings.state_file)
        try:
            settings.state_file.chmod(0o600)
        except OSError:
            pass
