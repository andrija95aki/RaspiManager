"""Dashboard endpoints for the journald log viewer (query + live follow)."""
from __future__ import annotations

import asyncio

from fastapi import APIRouter, Depends, Query, WebSocket

from .. import auth
from ..system import logs

router = APIRouter(prefix="/api/system/logs", tags=["logs"])


@router.get("")
def query(
    user: str = Depends(auth.require_user),
    unit: str | None = Query(default=None),
    lines: int = Query(default=200, ge=1, le=2000),
) -> dict:
    return {"entries": logs.query(unit or None, lines)}


@router.websocket("/stream")
async def stream(websocket: WebSocket) -> None:
    await websocket.accept()
    if not await auth.require_user_ws(websocket):
        return
    unit = websocket.query_params.get("unit") or None
    try:
        async for entry in logs.follow(unit):
            await websocket.send_json(entry)
    except (asyncio.CancelledError, Exception):
        pass
