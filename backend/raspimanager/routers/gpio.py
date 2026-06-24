"""Dashboard endpoints for GPIO control."""
from __future__ import annotations

from fastapi import APIRouter, Depends, HTTPException
from pydantic import BaseModel

from .. import auth
from ..system import gpio

router = APIRouter(prefix="/api/system/gpio", tags=["gpio"])


class ConfigureBody(BaseModel):
    mode: str            # input | output
    pull: str = "off"    # off | up | down


class WriteBody(BaseModel):
    value: int           # 0 | 1


@router.get("")
def list_pins(user: str = Depends(auth.require_user)) -> dict:
    return gpio.list_pins()


@router.post("/{bcm}/configure")
def configure(bcm: int, body: ConfigureBody, user: str = Depends(auth.require_user)) -> dict:
    ok, message = gpio.configure(bcm, body.mode, body.pull)
    if not ok:
        raise HTTPException(status_code=400, detail=message)
    return {"ok": True, "message": message, "pins": gpio.list_pins()["pins"]}


@router.post("/{bcm}/write")
def write(bcm: int, body: WriteBody, user: str = Depends(auth.require_user)) -> dict:
    ok, message = gpio.write(bcm, body.value)
    if not ok:
        raise HTTPException(status_code=400, detail=message)
    return {"ok": True, "message": message, "pins": gpio.list_pins()["pins"]}
