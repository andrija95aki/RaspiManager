"""Setup-wizard endpoints — only meaningful while the device is unprovisioned."""
from __future__ import annotations

import asyncio
import logging

from fastapi import APIRouter, HTTPException
from pydantic import BaseModel

from .. import auth, state as state_mod
from ..system import network, provisioning

log = logging.getLogger("raspimanager.setup")
router = APIRouter(prefix="/api/setup", tags=["setup"])


class WifiConnectBody(BaseModel):
    ssid: str
    password: str | None = None


class ProvisionBody(BaseModel):
    username: str
    password: str
    # Network choice from the wizard.
    network_mode: str  # "lan" | "wifi"
    wifi_ssid: str | None = None
    wifi_password: str | None = None


def _guard_unprovisioned() -> None:
    if state_mod.load().provisioned:
        raise HTTPException(status_code=409, detail="Device already provisioned")


@router.get("/lan")
def lan_status() -> dict:
    """Whether the LAN cable already provides internet (skip Wi-Fi if so)."""
    _guard_unprovisioned()
    return network.lan_status()


@router.get("/wifi/scan")
def wifi_scan() -> dict:
    _guard_unprovisioned()
    return {"networks": network.scan_wifi()}


@router.post("/wifi/connect")
def wifi_connect(body: WifiConnectBody) -> dict:
    """Test-join a Wi-Fi network during the wizard."""
    _guard_unprovisioned()
    ok, message = network.connect_wifi(body.ssid, body.password)
    if not ok:
        raise HTTPException(status_code=400, detail=message)
    return {"ok": True, "message": message}


@router.post("/provision")
async def provision(body: ProvisionBody) -> dict:
    """Final wizard step: validate, create user, set hostname, persist state."""
    _guard_unprovisioned()

    ok, msg = provisioning.validate_username(body.username)
    if not ok:
        raise HTTPException(status_code=400, detail=msg)
    ok, msg = provisioning.validate_password(body.password)
    if not ok:
        raise HTTPException(status_code=400, detail=msg)
    if body.network_mode not in ("lan", "wifi"):
        raise HTTPException(status_code=400, detail="network_mode must be 'lan' or 'wifi'")

    # If Wi-Fi was chosen, make sure we can actually join it before committing.
    if body.network_mode == "wifi":
        if not body.wifi_ssid:
            raise HTTPException(status_code=400, detail="wifi_ssid required for wifi mode")
        ok, message = network.connect_wifi(body.wifi_ssid, body.wifi_password)
        if not ok:
            raise HTTPException(status_code=400, detail=f"Wi-Fi: {message}")

    hostname = provisioning.hostname_for(body.username)
    ok, msg = provisioning.create_sudo_user(body.username, body.password)
    if not ok:
        raise HTTPException(status_code=500, detail=msg)
    provisioning.set_hostname(hostname)

    st = state_mod.load()
    st.provisioned = True
    st.username = body.username
    st.hostname = hostname
    st.password_hash = auth.hash_password(body.password)
    st.network_mode = body.network_mode
    st.wifi_ssid = body.wifi_ssid if body.network_mode == "wifi" else None
    state_mod.save(st)

    # Tear down the captive AP shortly after responding so the client can read
    # the success screen first. The systemd unit brings the dashboard up on the
    # new network.
    async def _finish() -> None:
        await asyncio.sleep(2)
        network.stop_ap()
        log.info("Provisioning complete; AP stopped, hostname=%s", hostname)

    asyncio.create_task(_finish())
    return {"ok": True, "hostname": hostname, "username": body.username}
