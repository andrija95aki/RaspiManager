"""WebSocket endpoint for the browser CLI (real bash over a PTY)."""
from __future__ import annotations

from fastapi import APIRouter, WebSocket

from .. import auth
from ..system import terminal

router = APIRouter(tags=["terminal"])


@router.websocket("/api/terminal/ws")
async def terminal_ws(websocket: WebSocket) -> None:
    await websocket.accept()
    if not await auth.require_user_ws(websocket):
        return
    await terminal.bridge(websocket)
