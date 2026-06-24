"""Dashboard endpoints for systemd service management."""
from __future__ import annotations

from fastapi import APIRouter, Depends, HTTPException
from pydantic import BaseModel

from .. import auth
from ..system import services

router = APIRouter(prefix="/api/system/services", tags=["services"])


class ActionBody(BaseModel):
    action: str  # start | stop | restart | enable | disable


@router.get("")
def list_services(user: str = Depends(auth.require_user)) -> dict:
    return {"services": services.list_services()}


@router.get("/{unit}")
def detail(unit: str, user: str = Depends(auth.require_user)) -> dict:
    if not services.valid_unit(unit):
        raise HTTPException(status_code=400, detail="Invalid unit name")
    return services.service_detail(unit)


@router.post("/{unit}")
def control(unit: str, body: ActionBody, user: str = Depends(auth.require_user)) -> dict:
    ok, message = services.control(unit, body.action)
    if not ok:
        raise HTTPException(status_code=400, detail=message)
    return {"ok": True, "message": message, "detail": services.service_detail(unit)}
