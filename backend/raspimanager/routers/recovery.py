"""Network-recovery endpoints — used by the forced reconnect wizard.

When a *provisioned* device loses its saved Wi-Fi, the connectivity watchdog
(see system/watchdog.py) raises the captive fallback AP. The web UI then shows a
network-only wizard (no dashboard, no login) so the owner can point the device at
a reachable network. These endpoints back that wizard.

They are only usable while recovery is actually active (or in dev mode, so the
flow can be exercised). Joining a new network requires tearing the AP down first
(the single radio can't be both AP and client), so the client browser — which is
connected *via* that AP — will drop. We therefore respond first, then switch in
the background, and bring the AP back if the join fails so the user can retry.
"""
from __future__ import annotations

import asyncio
import logging

from fastapi import APIRouter, HTTPException
from pydantic import BaseModel

from ..config import settings
from ..system import network, watchdog

log = logging.getLogger("raspimanager.recovery")
router = APIRouter(prefix="/api/recovery", tags=["recovery"])


class WifiConnectBody(BaseModel):
    ssid: str
    password: str | None = None


def _guard_recovery() -> None:
    if settings.dev_mode:
        return
    if not watchdog.status()["recovery_mode"]:
        raise HTTPException(status_code=409, detail="Device is not in recovery mode")


@router.get("/status")
def recovery_status() -> dict:
    return watchdog.status()


@router.get("/wifi/scan")
def recovery_scan() -> dict:
    _guard_recovery()
    return {"networks": network.scan_wifi()}


@router.post("/wifi/connect")
async def recovery_connect(body: WifiConnectBody) -> dict:
    """Join the chosen network. The AP is dropped to free the radio, so the
    response is sent first and the switch happens in the background."""
    _guard_recovery()
    if not body.ssid:
        raise HTTPException(status_code=400, detail="ssid required")

    async def _switch() -> None:
        # Let the HTTP response flush to the (AP-connected) client first.
        await asyncio.sleep(2)
        loop = asyncio.get_running_loop()
        network.stop_ap()
        ok, message = await loop.run_in_executor(
            None, network.connect_wifi, body.ssid, body.password
        )
        if ok:
            log.warning("recovery: joined %s; watchdog will keep AP down", body.ssid)
        else:
            log.error("recovery: failed to join %s (%s); restoring AP", body.ssid, message)
            network.start_ap()

    asyncio.create_task(_switch())
    return {
        "ok": True,
        "message": (
            f"Connecting to {body.ssid}. The RaspiManager network will "
            "disconnect; if the join fails it reappears so you can retry."
        ),
    }
