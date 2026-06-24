"""Network control via NetworkManager (`nmcli`).

Bookworm ships NetworkManager, so a single tool manages the access point, the
client Wi-Fi connection, and connectivity checks. In dev mode mutating calls are
faked (see platform.run) and scans return a small sample list.
"""
from __future__ import annotations

import logging
from typing import Optional

from ..config import settings
from ..platform import run

log = logging.getLogger("raspimanager.network")

AP_CONNECTION = "RaspiManager-AP"

_DEV_SAMPLE_NETWORKS = [
    {"ssid": "HomeWiFi", "signal": 88, "security": "WPA2", "in_use": False},
    {"ssid": "Neighbour_5G", "signal": 61, "security": "WPA2", "in_use": False},
    {"ssid": "OpenCafe", "signal": 44, "security": "", "in_use": False},
]


def has_internet() -> bool:
    """True if NetworkManager reports full connectivity (used for LAN detection)."""
    res = run(["nmcli", "-t", "-f", "CONNECTIVITY", "general", "status"])
    if res.ok and res.stdout.strip():
        return res.stdout.strip().lower() == "full"
    # Fallback for non-NM hosts / dev: a quick reachability probe.
    ping = run(["ping", "-c", "1", "-W", "2", "1.1.1.1"])
    return ping.ok


def ethernet_connected() -> bool:
    """True if a wired interface has an active connection (LAN cable in use)."""
    res = run(["nmcli", "-t", "-f", "DEVICE,TYPE,STATE", "device", "status"])
    if not res.ok:
        return False
    for line in res.stdout.splitlines():
        parts = line.split(":")
        if len(parts) >= 3 and parts[1] == "ethernet" and parts[2] == "connected":
            return True
    return False


def wifi_client_connected() -> bool:
    """True if ap_iface is associated as a Wi-Fi *client* (not running our AP).

    This is the "a known network is available" signal: NetworkManager only
    reports the device as `connected` once it has joined one of its saved
    profiles.
    """
    res = run(["nmcli", "-t", "-f", "DEVICE,TYPE,STATE,CONNECTION", "device", "status"])
    if not res.ok:
        return False
    for line in res.stdout.splitlines():
        # CONNECTION may itself contain colons; only the first three fields matter.
        parts = line.split(":")
        if len(parts) >= 4 and parts[0] == settings.ap_iface and parts[1] == "wifi":
            connection = ":".join(parts[3:])
            return parts[2] == "connected" and connection != AP_CONNECTION
    return False


def ap_active() -> bool:
    """True if our captive AP connection is currently up."""
    res = run(["nmcli", "-t", "-f", "NAME", "connection", "show", "--active"])
    return res.ok and any(
        line.strip() == AP_CONNECTION for line in res.stdout.splitlines()
    )


def connectivity_ok() -> bool:
    """True if the device has a usable network path.

    Either a wired connection that actually reaches the internet, or an
    associated Wi-Fi client link. Used by the connectivity watchdog to decide
    whether the fallback access point is needed.
    """
    if ethernet_connected() and has_internet():
        return True
    return wifi_client_connected()


def lan_status() -> dict:
    """Summary the wizard uses to decide whether to skip Wi-Fi selection."""
    eth = ethernet_connected()
    return {
        "ethernet_connected": eth,
        "internet": has_internet(),
        # If the cable already gives us internet, Wi-Fi is optional.
        "wifi_required": not (eth and has_internet()),
    }


def scan_wifi() -> list[dict]:
    """Return nearby Wi-Fi networks, strongest first, de-duplicated by SSID."""
    if settings.dev_mode:
        return _DEV_SAMPLE_NETWORKS
    run(["nmcli", "device", "wifi", "rescan"], timeout=10)
    res = run(
        ["nmcli", "-t", "-f", "IN-USE,SSID,SIGNAL,SECURITY", "device", "wifi", "list"]
    )
    seen: dict[str, dict] = {}
    for line in res.stdout.splitlines():
        # Fields are colon-separated; nmcli escapes literal colons as "\:".
        parts = line.replace("\\:", "\x00").split(":")
        if len(parts) < 4:
            continue
        in_use, ssid, signal, security = (p.replace("\x00", ":") for p in parts[:4])
        ssid = ssid.strip()
        if not ssid:
            continue
        try:
            sig = int(signal)
        except ValueError:
            sig = 0
        entry = {
            "ssid": ssid,
            "signal": sig,
            "security": security.strip(),
            "in_use": in_use.strip() == "*",
        }
        if ssid not in seen or sig > seen[ssid]["signal"]:
            seen[ssid] = entry
    return sorted(seen.values(), key=lambda x: x["signal"], reverse=True)


def connect_wifi(ssid: str, password: Optional[str]) -> tuple[bool, str]:
    """Join a Wi-Fi network. Returns (ok, message)."""
    cmd = ["nmcli", "device", "wifi", "connect", ssid]
    if password:
        cmd += ["password", password]
    cmd += ["ifname", settings.ap_iface]
    res = run(cmd, mutating=True, fake_stdout=f"[dev] would connect to {ssid}", timeout=45)
    if res.ok:
        return True, f"Connected to {ssid}"
    return False, (res.stderr or res.stdout or "Failed to connect").strip()


# --- Access point / captive portal ---------------------------------------

def start_ap() -> tuple[bool, str]:
    """Bring up an OPEN host AP + shared networking for the captive portal.

    `ipv4.method shared` makes NetworkManager run a dnsmasq for DHCP/DNS on the
    AP. The dnsmasq-shared.d snippet (installed by the image) points every DNS
    name at us, which is what makes the captive redirect work.
    """
    ssid = _ap_ssid()
    # Replace any stale profile so re-runs are idempotent.
    run(["nmcli", "connection", "delete", AP_CONNECTION], mutating=True)
    run(
        [
            "nmcli", "connection", "add",
            "type", "wifi", "ifname", settings.ap_iface,
            "con-name", AP_CONNECTION, "autoconnect", "no",
            "ssid", ssid,
        ],
        mutating=True,
        fake_stdout=f"[dev] would create AP {ssid}",
    )
    run(
        [
            "nmcli", "connection", "modify", AP_CONNECTION,
            "802-11-wireless.mode", "ap",
            "802-11-wireless.band", "bg",
            "ipv4.method", "shared",
            "ipv4.addresses", f"{settings.ap_address}/24",
        ],
        mutating=True,
    )
    up = run(
        ["nmcli", "connection", "up", AP_CONNECTION],
        mutating=True,
        fake_stdout=f"[dev] would start AP {ssid}",
        timeout=30,
    )
    return up.ok, ssid


def stop_ap() -> bool:
    res = run(["nmcli", "connection", "down", AP_CONNECTION], mutating=True)
    run(["nmcli", "connection", "delete", AP_CONNECTION], mutating=True)
    return res.ok


def _ap_ssid() -> str:
    # Append a short stable suffix from the CPU serial so multiple devices differ.
    suffix = "0000"
    try:
        with open("/proc/cpuinfo") as fh:
            for line in fh:
                if line.lower().startswith("serial"):
                    suffix = line.strip().split(":")[-1].strip()[-4:].upper()
                    break
    except OSError:
        pass
    return f"{settings.ap_ssid_prefix}-{suffix}"
