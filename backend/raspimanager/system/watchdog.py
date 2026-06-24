"""Connectivity watchdog.

Once a device is provisioned it normally reaches the network over Wi-Fi (or a
LAN cable). If that connection drops — the Wi-Fi password changed, the router
went away, the device was carried somewhere new — the dashboard becomes
unreachable and there is no way back in.

This watchdog notices a *sustained* loss of connectivity and, after a short
grace period (default 60s), brings the captive access point back up so the owner
can connect to the device directly and reconfigure it, exactly like first-time
setup. When connectivity returns it tears the fallback AP back down.

It only acts on a *provisioned* device; an unprovisioned device already serves
the captive AP from boot (see raspimanager-ap.service), so the watchdog stays
out of the way until setup is complete.
"""
from __future__ import annotations

import asyncio
import logging
import time

from .. import state as state_mod
from ..config import settings
from . import network

log = logging.getLogger("raspimanager.watchdog")

# Snapshot of the watchdog's view of the world, read by /api/state so the web UI
# can switch to the forced "reconnect" wizard while the fallback AP is up.
_status: dict = {"running": False, "fallback_active": False, "offline": False}


def status() -> dict:
    """Current watchdog status. ``recovery_mode`` is True when a provisioned
    device has lost its network and is only reachable via the fallback AP."""
    st = dict(_status)
    st["recovery_mode"] = bool(st["running"] and st["fallback_active"])
    return st


def _tick(offline_since: float | None, fallback_active: bool, grace: float):
    """One synchronous poll. Returns the next (offline_since, fallback_active).

    Runs nmcli (blocking) so it is executed off the event loop by run_forever.
    """
    if not state_mod.load().provisioned:
        # Unprovisioned devices are handled by raspimanager-ap.service. If we
        # somehow raised a fallback AP earlier, leave teardown to provisioning.
        return None, fallback_active

    now = time.monotonic()

    if network.connectivity_ok():
        if fallback_active:
            log.info("connectivity restored; taking fallback access point down")
            network.stop_ap()
        elif offline_since is not None:
            log.info("connectivity restored before fallback was needed")
        return None, False

    # Offline. While we are the AP we cannot also be a Wi-Fi client on the same
    # radio, so just hold the AP up and keep waiting for recovery (e.g. a LAN
    # cable, or the owner reconfiguring Wi-Fi via the portal).
    if fallback_active or network.ap_active():
        return offline_since, True

    if offline_since is None:
        log.warning("connectivity lost; starting %.0fs grace timer", grace)
        return now, False

    elapsed = now - offline_since
    if elapsed >= grace:
        log.warning(
            "no connectivity for %.0fs; bringing up fallback access point", elapsed
        )
        ok, ssid = network.start_ap()
        if ok:
            log.warning("fallback access point up: %s", ssid)
            return offline_since, True
        log.error("failed to bring up fallback access point (%s); will retry", ssid)
        return offline_since, False

    return offline_since, False


async def run_forever() -> None:
    """Poll connectivity forever and toggle the fallback AP. Runs for app life."""
    grace = settings.watchdog_grace_seconds
    poll = settings.watchdog_poll_seconds
    log.info("connectivity watchdog started (grace=%.0fs, poll=%.0fs)", grace, poll)

    loop = asyncio.get_running_loop()
    offline_since: float | None = None
    fallback_active = False
    _status["running"] = True

    try:
        while True:
            try:
                offline_since, fallback_active = await loop.run_in_executor(
                    None, _tick, offline_since, fallback_active, grace
                )
                _status["fallback_active"] = fallback_active
                _status["offline"] = offline_since is not None or fallback_active
            except asyncio.CancelledError:
                raise
            except Exception:  # a transient nmcli hiccup must not kill the watchdog
                log.exception("watchdog tick failed")
            await asyncio.sleep(poll)
    finally:
        _status["running"] = False
