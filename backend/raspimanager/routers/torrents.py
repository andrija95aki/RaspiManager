"""Torrent manager: API proxy to qBittorrent-nox + a login-gated web page.

Page at /torrents (redirects to / if not logged in); JSON API under /api/torrents/*
(all require a dashboard session). The backend talks to qbittorrent-nox on
localhost."""
from __future__ import annotations

from pathlib import Path

from fastapi import APIRouter, Depends, HTTPException, Query, Request
from fastapi.responses import FileResponse, HTMLResponse, RedirectResponse
from pydantic import BaseModel

from .. import auth
from ..system import torrents

router = APIRouter(tags=["torrents"])
_PAGE = Path(__file__).resolve().parent.parent / "torrents.html"


def _guard(fn, *a, **k):
    try:
        return fn(*a, **k)
    except torrents.TorrentError as e:
        raise HTTPException(status_code=e.code, detail=e.message)


# --- bodies ------------------------------------------------------------------
class AddBody(BaseModel):
    magnet: str
    savepath: str | None = None

class HashBody(BaseModel):
    hash: str

class DeleteBody(BaseModel):
    hash: str
    delete_files: bool = False

class LimitBody(BaseModel):
    hash: str | None = None        # None => global limits
    dl: int | None = None          # bytes/s, 0 = unlimited
    up: int | None = None

class PrioBody(BaseModel):
    hash: str
    ids: list[int]
    priority: int                  # 0 skip, 1 normal, 6 high, 7 max

class PathBody(BaseModel):
    path: str


# --- page --------------------------------------------------------------------
@router.get("/torrents", response_class=HTMLResponse)
def torrents_page(request: Request):
    if not auth.read_session(request.cookies.get(auth.COOKIE_NAME)):
        return RedirectResponse("/", status_code=302)
    if _PAGE.exists():
        return FileResponse(_PAGE)
    return HTMLResponse("<h1>torrents page missing</h1>", status_code=500)


# --- API ---------------------------------------------------------------------
@router.get("/api/torrents/list")
def api_list(user: str = Depends(auth.require_user)):
    return _guard(torrents.list_torrents)

@router.post("/api/torrents/add")
def api_add(b: AddBody, user: str = Depends(auth.require_user)):
    return _guard(torrents.add_magnet, b.magnet, b.savepath)

@router.post("/api/torrents/pause")
def api_pause(b: HashBody, user: str = Depends(auth.require_user)):
    return _guard(torrents.pause, b.hash)

@router.post("/api/torrents/resume")
def api_resume(b: HashBody, user: str = Depends(auth.require_user)):
    return _guard(torrents.resume, b.hash)

@router.post("/api/torrents/recheck")
def api_recheck(b: HashBody, user: str = Depends(auth.require_user)):
    return _guard(torrents.recheck, b.hash)

@router.post("/api/torrents/delete")
def api_delete(b: DeleteBody, user: str = Depends(auth.require_user)):
    return _guard(torrents.delete, b.hash, b.delete_files)

@router.post("/api/torrents/limits")
def api_limits(b: LimitBody, user: str = Depends(auth.require_user)):
    if b.hash:
        return _guard(torrents.set_torrent_limits, b.hash, b.dl, b.up)
    return _guard(torrents.set_global_limits, b.dl, b.up)

@router.get("/api/torrents/files")
def api_files(hash: str = Query(...), user: str = Depends(auth.require_user)):
    return _guard(torrents.files, hash)

@router.post("/api/torrents/fileprio")
def api_fileprio(b: PrioBody, user: str = Depends(auth.require_user)):
    return _guard(torrents.set_file_priority, b.hash, b.ids, b.priority)

@router.get("/api/torrents/savepath")
def api_get_savepath(user: str = Depends(auth.require_user)):
    return {"save_path": _guard(torrents.get_save_path)}

@router.post("/api/torrents/savepath")
def api_set_savepath(b: PathBody, user: str = Depends(auth.require_user)):
    return _guard(torrents.set_save_path, b.path)
