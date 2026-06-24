"""systemd service management via `systemctl`.

In dev mode (no systemd) a representative sample is returned so the UI works.
"""
from __future__ import annotations

import re

from ..config import settings
from ..platform import run

# Only allow controlling sanely-named units, and only these verbs.
_UNIT_RE = re.compile(r"^[A-Za-z0-9@._\-\\:]+\.service$")
ALLOWED_ACTIONS = {"start", "stop", "restart", "enable", "disable"}

_DEV_SAMPLE = [
    {"unit": "raspimanager.service", "description": "RaspiManager web management server", "load": "loaded", "active": "active", "sub": "running", "enabled": "enabled"},
    {"unit": "ssh.service", "description": "OpenBSD Secure Shell server", "load": "loaded", "active": "active", "sub": "running", "enabled": "enabled"},
    {"unit": "NetworkManager.service", "description": "Network Manager", "load": "loaded", "active": "active", "sub": "running", "enabled": "enabled"},
    {"unit": "avahi-daemon.service", "description": "Avahi mDNS/DNS-SD Stack", "load": "loaded", "active": "active", "sub": "running", "enabled": "enabled"},
    {"unit": "cron.service", "description": "Regular background program processing daemon", "load": "loaded", "active": "active", "sub": "running", "enabled": "enabled"},
    {"unit": "bluetooth.service", "description": "Bluetooth service", "load": "loaded", "active": "inactive", "sub": "dead", "enabled": "disabled"},
]


def valid_unit(unit: str) -> bool:
    return bool(_UNIT_RE.match(unit or ""))


def list_services() -> list[dict]:
    if settings.dev_mode:
        return _DEV_SAMPLE

    # Active/loaded state for all service units.
    res = run([
        "systemctl", "list-units", "--type=service", "--all",
        "--no-legend", "--no-pager", "--plain",
    ])
    rows: dict[str, dict] = {}
    for line in res.stdout.splitlines():
        parts = line.split(None, 4)
        if len(parts) < 4 or not parts[0].endswith(".service"):
            continue
        unit, load, active, sub = parts[0], parts[1], parts[2], parts[3]
        desc = parts[4] if len(parts) > 4 else ""
        rows[unit] = {
            "unit": unit, "load": load, "active": active,
            "sub": sub, "description": desc, "enabled": "unknown",
        }

    # Enabled/disabled state in one call.
    en = run(["systemctl", "list-unit-files", "--type=service", "--no-legend", "--no-pager", "--plain"])
    for line in en.stdout.splitlines():
        parts = line.split(None, 2)
        if len(parts) >= 2 and parts[0] in rows:
            rows[parts[0]]["enabled"] = parts[1]

    return sorted(rows.values(), key=lambda r: r["unit"])


def service_detail(unit: str) -> dict:
    if settings.dev_mode:
        base = next((s for s in _DEV_SAMPLE if s["unit"] == unit), None)
        if not base:
            return {"unit": unit, "found": False}
        return {**base, "found": True, "main_pid": 1234, "memory": 18_900_000, "since": "Thu 2026-06-19 22:00:00 UTC"}

    props = run([
        "systemctl", "show", unit,
        "--property=ActiveState,SubState,UnitFileState,Description,MainPID,"
        "MemoryCurrent,ActiveEnterTimestamp,LoadState",
    ])
    kv: dict[str, str] = {}
    for line in props.stdout.splitlines():
        if "=" in line:
            k, v = line.split("=", 1)
            kv[k] = v
    if not kv:
        return {"unit": unit, "found": False}

    def _int(v: str):
        try:
            return int(v)
        except (ValueError, TypeError):
            return None

    return {
        "unit": unit,
        "found": kv.get("LoadState") != "not-found",
        "description": kv.get("Description", ""),
        "active": kv.get("ActiveState", ""),
        "sub": kv.get("SubState", ""),
        "enabled": kv.get("UnitFileState", "unknown"),
        "main_pid": _int(kv.get("MainPID", "0")) or None,
        "memory": _int(kv.get("MemoryCurrent", "")),
        "since": kv.get("ActiveEnterTimestamp", ""),
    }


def control(unit: str, action: str) -> tuple[bool, str]:
    if action not in ALLOWED_ACTIONS:
        return False, f"Unsupported action '{action}'"
    if not valid_unit(unit):
        return False, "Invalid unit name"
    res = run(
        ["systemctl", action, unit],
        mutating=True,
        fake_stdout=f"[dev] would {action} {unit}",
        timeout=30,
    )
    if res.ok:
        return True, f"{action} {unit}: ok"
    return False, (res.stderr or res.stdout or "command failed").strip()
