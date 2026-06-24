"""Samba share management endpoints."""
from __future__ import annotations

from fastapi import APIRouter, Depends, HTTPException
from pydantic import BaseModel

from .. import auth
from ..system import samba

router = APIRouter(prefix="/api/samba", tags=["samba"])


class ShareBody(BaseModel):
    shares: list[dict] | None = None   # None = use defaults


class WritableBody(BaseModel):
    share: str
    writable: bool


def _guard(fn, *a, **k):
    try:
        return fn(*a, **k)
    except samba.SambaError as e:
        raise HTTPException(status_code=e.code, detail=e.message)


@router.get("/status")
def api_status(user: str = Depends(auth.require_user)):
    return samba.status()


@router.post("/enable")
def api_enable(b: ShareBody, user: str = Depends(auth.require_user)):
    return _guard(samba.enable, b.shares)


@router.post("/disable")
def api_disable(user: str = Depends(auth.require_user)):
    return _guard(samba.disable)


@router.post("/writable")
def api_writable(b: WritableBody, user: str = Depends(auth.require_user)):
    return _guard(samba.set_share_writable, b.share, b.writable)
