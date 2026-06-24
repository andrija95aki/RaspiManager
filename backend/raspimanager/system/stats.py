"""System telemetry: CPU, memory, temperature, disk, processes, uptime.

Uses psutil (cross-platform) plus Pi-specific reads (vcgencmd / thermal zone)
when available. Everything degrades gracefully off-device.
"""
from __future__ import annotations

import time
from pathlib import Path
from typing import Optional

import psutil

from ..platform import run

_BOOT_TIME = psutil.boot_time()


def _cpu_temp() -> Optional[float]:
    # Preferred: the kernel thermal zone (works on the Pi without root).
    tz = Path("/sys/class/thermal/thermal_zone0/temp")
    try:
        return round(int(tz.read_text().strip()) / 1000.0, 1)
    except (OSError, ValueError):
        pass
    # Fallback: psutil sensors (Linux only).
    try:
        temps = psutil.sensors_temperatures()  # type: ignore[attr-defined]
        for entries in temps.values():
            if entries:
                return round(entries[0].current, 1)
    except (AttributeError, OSError):
        pass
    return None


def _load_avg() -> list[float]:
    try:
        return [round(x, 2) for x in psutil.getloadavg()]
    except (AttributeError, OSError):
        return [0.0, 0.0, 0.0]


def snapshot(top_n: int = 8) -> dict:
    """One full telemetry sample for the dashboard."""
    vm = psutil.virtual_memory()
    swap = psutil.swap_memory()
    disk = psutil.disk_usage("/")

    procs = []
    for p in psutil.process_iter(["pid", "name", "username", "cpu_percent", "memory_percent"]):
        try:
            info = p.info
            procs.append(
                {
                    "pid": info["pid"],
                    "name": info.get("name") or "?",
                    "user": info.get("username") or "?",
                    "cpu": round(info.get("cpu_percent") or 0.0, 1),
                    "mem": round(info.get("memory_percent") or 0.0, 1),
                }
            )
        except (psutil.NoSuchProcess, psutil.AccessDenied):
            continue
    procs.sort(key=lambda x: x["cpu"], reverse=True)

    per_core = psutil.cpu_percent(percpu=True)

    return {
        "timestamp": time.time(),
        "cpu": {
            "percent": round(psutil.cpu_percent(), 1),
            "per_core": [round(c, 1) for c in per_core],
            "count": psutil.cpu_count(logical=True),
            "load_avg": _load_avg(),
            "freq_mhz": round(getattr(psutil.cpu_freq(), "current", 0) or 0),
        },
        "memory": {
            "total": vm.total,
            "used": vm.used,
            "available": vm.available,
            "percent": vm.percent,
            "swap_total": swap.total,
            "swap_used": swap.used,
            "swap_percent": swap.percent,
        },
        "temperature_c": _cpu_temp(),
        "disk": {
            "total": disk.total,
            "used": disk.used,
            "free": disk.free,
            "percent": disk.percent,
        },
        "uptime_seconds": int(time.time() - _BOOT_TIME),
        "processes": {
            "total": len(procs),
            "top": procs[:top_n],
        },
    }


def host_info() -> dict:
    """Slow-changing facts shown on the dashboard (hostname, model, OS, IPs)."""
    model = ""
    try:
        model = Path("/proc/device-tree/model").read_text(errors="ignore").strip("\x00").strip()
    except OSError:
        pass

    os_pretty = ""
    try:
        for line in Path("/etc/os-release").read_text().splitlines():
            if line.startswith("PRETTY_NAME="):
                os_pretty = line.split("=", 1)[1].strip().strip('"')
    except OSError:
        pass

    addrs: dict[str, list[str]] = {}
    for iface, snics in psutil.net_if_addrs().items():
        if iface == "lo":
            continue
        ips = [s.address for s in snics if s.family.name == "AF_INET"]
        if ips:
            addrs[iface] = ips

    hostname = run(["hostname"]).stdout.strip() or "raspberrypi"
    return {
        "hostname": hostname,
        "model": model or "Unknown device",
        "os": os_pretty or "Unknown OS",
        "kernel": run(["uname", "-r"]).stdout.strip(),
        "addresses": addrs,
    }
