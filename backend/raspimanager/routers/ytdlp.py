"""yt-dlp download manager endpoints + page."""
from __future__ import annotations

from pathlib import Path

from fastapi import APIRouter, Depends, WebSocket
from fastapi.responses import FileResponse, HTMLResponse, RedirectResponse
from pydantic import BaseModel

from .. import auth
from ..system import ytdlp

router = APIRouter(tags=["ytdlp"])
_PAGE = Path(__file__).resolve().parent.parent / "ytdlp.html"


class DownloadBody(BaseModel):
    url: str
    dest: str | None = None
    audio_only: bool = False
    quality: str = "best"   # "best" | "1080p" | "720p"

class CancelBody(BaseModel):
    job_id: str


@router.get("/ytdlp", response_class=HTMLResponse)
def ytdlp_page(request_obj=None):
    from fastapi import Request
    if _PAGE.exists():
        return FileResponse(_PAGE)
    return HTMLResponse("<h1>ytdlp page missing</h1>", status_code=500)


@router.get("/api/ytdlp/jobs")
def api_jobs(user: str = Depends(auth.require_user)):
    jobs = ytdlp.list_jobs()
    return {"jobs": [{k: v for k, v in j.items() if not k.startswith("_")} for j in jobs]}


@router.post("/api/ytdlp/download")
async def api_download(b: DownloadBody, user: str = Depends(auth.require_user)):
    job_id = await ytdlp.start(b.url, b.dest, b.audio_only, b.quality)
    return {"ok": True, "job_id": job_id}


@router.post("/api/ytdlp/cancel")
def api_cancel(b: CancelBody, user: str = Depends(auth.require_user)):
    try:
        return ytdlp.cancel(b.job_id)
    except ytdlp.YtdlpError as e:
        from fastapi import HTTPException
        raise HTTPException(status_code=e.code, detail=e.message)


@router.websocket("/api/ytdlp/stream")
async def api_stream(websocket: WebSocket):
    """Push job list updates every second while connection is open."""
    import asyncio, json
    await websocket.accept()
    if not await auth.require_user_ws(websocket):
        return
    try:
        while True:
            jobs = [{k: v for k, v in j.items() if not k.startswith("_")}
                    for j in ytdlp.list_jobs()]
            await websocket.send_text(json.dumps({"jobs": jobs}))
            await asyncio.sleep(1.0)
    except Exception:
        pass
