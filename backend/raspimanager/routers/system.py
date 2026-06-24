"""Dashboard endpoints: live stats, host info, SSH/VS Code connection details."""
from __future__ import annotations

import asyncio
import subprocess

from fastapi import APIRouter, Depends, WebSocket
from pydantic import BaseModel

from .. import auth, state as state_mod
from ..system import stats

router = APIRouter(prefix="/api/system", tags=["system"])


@router.get("/info")
def info(user: str = Depends(auth.require_user)) -> dict:
    return stats.host_info()


@router.get("/stats")
def current_stats(user: str = Depends(auth.require_user)) -> dict:
    return stats.snapshot()


@router.get("/connection")
def connection(user: str = Depends(auth.require_user)) -> dict:
    """SSH + VS Code Remote-SSH connection details for the dashboard cards."""
    st = state_mod.load()
    host = stats.host_info()
    primary_ip = None
    for ips in host["addresses"].values():
        if ips:
            primary_ip = ips[0]
            break
    username = st.username or "pi"
    hostname = st.hostname or host["hostname"]
    target = primary_ip or f"{hostname}.local"
    return {
        "username": username,
        "hostname": hostname,
        "ip": primary_ip,
        "mdns": f"{hostname}.local",
        "ssh_command": f"ssh {username}@{target}",
        # VS Code Remote-SSH host string + a ready-to-open URI.
        "vscode_host": f"{username}@{target}",
        "vscode_uri": f"vscode://vscode-remote/ssh-remote+{username}@{target}/home/{username}",
    }


@router.websocket("/stats/stream")
async def stats_stream(websocket: WebSocket) -> None:
    """Push a telemetry snapshot every second."""
    await websocket.accept()
    if not await auth.require_user_ws(websocket):
        return
    try:
        while True:
            await websocket.send_json(stats.snapshot())
            await asyncio.sleep(1.0)
    except Exception:
        pass


# --- shutdown / reboot -------------------------------------------------------

class ShutdownBody(BaseModel):
    reboot: bool = False
    minutes: int | None = None   # None = immediate; 0 = now; N = +N minutes


@router.post("/shutdown")
def do_shutdown(b: ShutdownBody, user: str = Depends(auth.require_user)) -> dict:
    if b.minutes is None or b.minutes <= 0:
        when = "now"
    else:
        when = f"+{b.minutes}"
    flag = "-r" if b.reboot else "-h"
    subprocess.Popen(["shutdown", flag, when])
    action = "reboot" if b.reboot else "shutdown"
    return {"ok": True, "action": action, "when": when}


@router.delete("/shutdown")
def cancel_shutdown(user: str = Depends(auth.require_user)) -> dict:
    r = subprocess.run(["shutdown", "-c"], capture_output=True, text=True)
    return {"ok": r.returncode == 0, "message": (r.stdout + r.stderr).strip()}


@router.get("/shutdown")
def shutdown_status(user: str = Depends(auth.require_user)) -> dict:
    """Check whether a shutdown is currently scheduled."""
    import os
    scheduled = os.path.exists("/run/systemd/shutdown/scheduled")
    info: dict = {"scheduled": scheduled}
    if scheduled:
        try:
            with open("/run/systemd/shutdown/scheduled") as f:
                for line in f:
                    k, _, v = line.strip().partition("=")
                    info[k.lower()] = v
        except OSError:
            pass
    return info


# --- apt update --------------------------------------------------------------

@router.websocket("/update/stream")
async def update_stream(websocket: WebSocket) -> None:
    """Stream apt-get update && apt-get upgrade -y output line by line."""
    await websocket.accept()
    if not await auth.require_user_ws(websocket):
        return
    try:
        for apt_cmd in [
            ["apt-get", "-q", "update"],
            ["apt-get", "-y", "-q", "upgrade"],
        ]:
            proc = await asyncio.create_subprocess_exec(
                *apt_cmd,
                stdout=asyncio.subprocess.PIPE,
                stderr=asyncio.subprocess.STDOUT,
                env={"DEBIAN_FRONTEND": "noninteractive", "PATH": "/usr/sbin:/usr/bin:/sbin:/bin"},
            )
            async for line in proc.stdout:
                await websocket.send_text(line.decode(errors="replace"))
            await proc.wait()
            await websocket.send_text(f"\n[exit:{proc.returncode}]\n")
            if proc.returncode != 0:
                break
        await websocket.send_text("[done]\n")
    except Exception as e:
        try:
            await websocket.send_text(f"[error:{e}]\n")
        except Exception:
            pass
