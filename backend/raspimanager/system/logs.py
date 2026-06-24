"""System log access via `journalctl`.

Provides a one-shot query and a live "follow" generator. In dev mode synthetic
entries are produced so the viewer works off-device.
"""
from __future__ import annotations

import asyncio
import json
import re
from typing import AsyncIterator, Optional

from ..config import settings
from ..platform import run

_UNIT_RE = re.compile(r"^[A-Za-z0-9@._\-\\:]+\.(service|socket|timer|target)$")

# journald numeric priorities → label.
PRIORITY = {
    0: "emerg", 1: "alert", 2: "crit", 3: "err",
    4: "warning", 5: "notice", 6: "info", 7: "debug",
}

_DEV_LINES = [
    ("info", "raspimanager.service", "Uvicorn running on http://0.0.0.0:80"),
    ("info", "NetworkManager.service", "device (wlan0): Activation: successful"),
    ("warning", "kernel", "hwmon hwmon1: temperature above threshold"),
    ("info", "ssh.service", "Accepted password for andrija from 10.0.0.4 port 5122"),
    ("err", "cron.service", "Job `backup.sh` exited with status 1"),
    ("info", "raspimanager.service", "GET /api/system/stats 200 OK"),
]


def valid_unit(unit: str) -> bool:
    return bool(_UNIT_RE.match(unit or ""))


def _parse_json_line(line: str) -> Optional[dict]:
    try:
        rec = json.loads(line)
    except json.JSONDecodeError:
        return None
    ts_us = rec.get("__REALTIME_TIMESTAMP")
    try:
        ts = int(ts_us) / 1_000_000 if ts_us else None
    except (ValueError, TypeError):
        ts = None
    msg = rec.get("MESSAGE", "")
    if isinstance(msg, list):  # journald can return byte arrays
        msg = "".join(chr(b) for b in msg if isinstance(b, int))
    try:
        prio = int(rec.get("PRIORITY", 6))
    except (ValueError, TypeError):
        prio = 6
    return {
        "time": ts,
        "priority": PRIORITY.get(prio, "info"),
        "unit": rec.get("_SYSTEMD_UNIT") or rec.get("SYSLOG_IDENTIFIER") or "system",
        "message": msg,
    }


def query(unit: Optional[str] = None, lines: int = 200) -> list[dict]:
    lines = max(1, min(lines, 2000))
    if settings.dev_mode:
        out = []
        base = 1_750_000_000.0
        for i in range(lines):
            prio, u, msg = _DEV_LINES[i % len(_DEV_LINES)]
            if unit and u != unit:
                continue
            out.append({"time": base + i, "priority": prio, "unit": u, "message": f"{msg} (#{i})"})
        return out[-lines:]

    cmd = ["journalctl", "--no-pager", "-o", "json", "-n", str(lines)]
    if unit:
        if not valid_unit(unit):
            return []
        cmd += ["-u", unit]
    res = run(cmd, timeout=20)
    entries = [e for e in (_parse_json_line(l) for l in res.stdout.splitlines()) if e]
    return entries


async def follow(unit: Optional[str] = None) -> AsyncIterator[dict]:
    """Yield new journal entries as they arrive (for the WebSocket stream)."""
    if settings.dev_mode:
        i = 0
        base = 1_750_000_000.0
        while True:
            prio, u, msg = _DEV_LINES[i % len(_DEV_LINES)]
            if not unit or u == unit:
                yield {"time": base + i, "priority": prio, "unit": u, "message": f"{msg} (live #{i})"}
            i += 1
            await asyncio.sleep(1.2)

    cmd = ["journalctl", "-f", "-n", "20", "-o", "json"]
    if unit and valid_unit(unit):
        cmd += ["-u", unit]
    proc = await asyncio.create_subprocess_exec(
        *cmd, stdout=asyncio.subprocess.PIPE, stderr=asyncio.subprocess.DEVNULL
    )
    assert proc.stdout is not None
    try:
        while True:
            raw = await proc.stdout.readline()
            if not raw:
                break
            entry = _parse_json_line(raw.decode(errors="replace"))
            if entry:
                yield entry
    finally:
        if proc.returncode is None:
            proc.terminate()
            try:
                await asyncio.wait_for(proc.wait(), timeout=3)
            except asyncio.TimeoutError:
                proc.kill()
