"""File manager: sandboxed CRUD endpoints + a self-contained web page, and
'play over HDMI' delegated to fb-menu. Page is served at /files (requires a
logged-in dashboard session) and the JSON API lives under /api/files/*."""
from __future__ import annotations

from pathlib import Path

from fastapi import (
    APIRouter,
    Depends,
    File,
    Form,
    HTTPException,
    Query,
    Request,
    UploadFile,
)
from fastapi.responses import FileResponse, HTMLResponse, RedirectResponse
from pydantic import BaseModel

from .. import auth
from ..system import files, mpv, subtitles

router = APIRouter(tags=["files"])

# The standalone page lives next to the package (sibling of main.py's package).
_PAGE = Path(__file__).resolve().parent.parent / "filemanager.html"


def _guard(fn, *args, **kwargs):
    """Run a files.* operation, mapping FileError to an HTTP error."""
    try:
        return fn(*args, **kwargs)
    except files.FileError as e:
        raise HTTPException(status_code=e.code, detail=e.message)
    except FileNotFoundError:
        raise HTTPException(status_code=404, detail="Not found")
    except FileExistsError:
        raise HTTPException(status_code=409, detail="Already exists")
    except PermissionError:
        raise HTTPException(status_code=403, detail="Permission denied")
    except OSError as e:
        raise HTTPException(status_code=400, detail=str(e))


# --- request bodies ----------------------------------------------------------
class WriteBody(BaseModel):
    path: str
    content: str

class CreateBody(BaseModel):
    parent: str
    name: str

class RenameBody(BaseModel):
    path: str
    new_name: str

class MoveBody(BaseModel):
    src: str
    dst_dir: str

class DeleteBody(BaseModel):
    paths: list[str]

class PathBody(BaseModel):
    path: str

class FavouriteBody(BaseModel):
    path: str
    label: str | None = None

class RemountBody(BaseModel):
    path: str
    writable: bool

class SubtitleFindBody(BaseModel):
    path: str
    language: str = "eng"

class SubDelayBody(BaseModel):
    delta: float | None = None
    absolute: float | None = None

class SubTrackBody(BaseModel):
    id: int | str   # numeric track ID or "no" to disable

class SubSettingsBody(BaseModel):
    scale: float | None = None
    color: str | None = None          # #RRGGBB
    color_alpha: int | None = None    # 0-100
    back_color: str | None = None
    back_color_alpha: int | None = None
    border_color: str | None = None
    border_color_alpha: int | None = None
    border_size: float | None = None
    pos: int | None = None            # 0=top … 100=default … 150=bottom
    bold: bool | None = None
    italic: bool | None = None
    delay: float | None = None
    sid: int | str | None = None

class SubCredBody(BaseModel):
    username: str
    password: str


# --- page (requires login; redirects to the dashboard to sign in) ------------
@router.get("/files", response_class=HTMLResponse)
def file_manager_page(request: Request):
    if not auth.read_session(request.cookies.get(auth.COOKIE_NAME)):
        return RedirectResponse("/", status_code=302)
    if _PAGE.exists():
        return FileResponse(_PAGE)
    return HTMLResponse("<h1>file manager page missing</h1>", status_code=500)


# --- listing / read ----------------------------------------------------------
@router.get("/api/files/list")
def api_list(path: str = Query("/home/andrija"), user: str = Depends(auth.require_user)):
    return _guard(files.list_dir, path)

@router.get("/api/files/read")
def api_read(path: str = Query(...), user: str = Depends(auth.require_user)):
    return _guard(files.read_text, path)

@router.get("/api/files/download")
def api_download(path: str = Query(...), user: str = Depends(auth.require_user)):
    p = _guard(files.resolve, path)
    if not p.is_file():
        raise HTTPException(status_code=400, detail="Not a file")
    return FileResponse(p, filename=p.name)


# --- mutations ---------------------------------------------------------------
@router.post("/api/files/write")
def api_write(b: WriteBody, user: str = Depends(auth.require_user)):
    return _guard(files.write_text, b.path, b.content)

@router.post("/api/files/mkdir")
def api_mkdir(b: CreateBody, user: str = Depends(auth.require_user)):
    return _guard(files.mkdir, b.parent, b.name)

@router.post("/api/files/newfile")
def api_newfile(b: CreateBody, user: str = Depends(auth.require_user)):
    return _guard(files.new_file, b.parent, b.name)

@router.post("/api/files/rename")
def api_rename(b: RenameBody, user: str = Depends(auth.require_user)):
    return _guard(files.rename, b.path, b.new_name)

@router.post("/api/files/move")
def api_move(b: MoveBody, user: str = Depends(auth.require_user)):
    return _guard(files.move, b.src, b.dst_dir)

@router.post("/api/files/copy")
def api_copy(b: MoveBody, user: str = Depends(auth.require_user)):
    return _guard(files.copy, b.src, b.dst_dir)

@router.post("/api/files/delete")
def api_delete(b: DeleteBody, user: str = Depends(auth.require_user)):
    return _guard(files.delete, b.paths)

@router.post("/api/files/upload")
def api_upload(parent: str = Form(...), file: UploadFile = File(...),
               user: str = Depends(auth.require_user)):
    return _guard(files.save_upload, parent, file.filename, file.file)


# --- favourites ---------------------------------------------------------------
@router.get("/api/files/favourites")
def api_favourites_list(user: str = Depends(auth.require_user)):
    return {"favourites": files.list_favourites()}

@router.post("/api/files/favourites")
def api_favourites_add(b: FavouriteBody, user: str = Depends(auth.require_user)):
    return {"favourites": _guard(files.add_favourite, b.path, b.label)}

@router.delete("/api/files/favourites")
def api_favourites_remove(b: PathBody, user: str = Depends(auth.require_user)):
    return {"favourites": _guard(files.remove_favourite, b.path)}


# --- write mode toggle -------------------------------------------------------
@router.get("/api/files/mount-info")
def api_mount_info(path: str = Query(...), user: str = Depends(auth.require_user)):
    return _guard(files.mount_info, path)

@router.post("/api/files/remount")
def api_remount(b: RemountBody, user: str = Depends(auth.require_user)):
    return _guard(files.remount, b.path, b.writable)


# --- mpv playback control + subtitle offset ----------------------------------
@router.get("/api/mpv/status")
def api_mpv_status(user: str = Depends(auth.require_user)):
    return mpv.status()

@router.post("/api/mpv/sub-delay")
def api_sub_delay(b: SubDelayBody, user: str = Depends(auth.require_user)):
    if b.absolute is not None:
        return mpv.set_sub_delay(b.absolute)
    if b.delta is not None:
        return mpv.adjust_sub_delay(b.delta)
    raise HTTPException(status_code=400, detail="Provide 'delta' or 'absolute'")

@router.post("/api/mpv/pause")
def api_mpv_pause(user: str = Depends(auth.require_user)):
    return mpv.pause_toggle()

@router.get("/api/mpv/tracks")
def api_mpv_tracks(user: str = Depends(auth.require_user)):
    return {"tracks": mpv.sub_tracks()}

@router.post("/api/mpv/sub-track")
def api_mpv_sub_track(b: SubTrackBody, user: str = Depends(auth.require_user)):
    return mpv.set_sid(b.id)

@router.get("/api/mpv/sub-settings")
def api_mpv_sub_settings(user: str = Depends(auth.require_user)):
    return mpv.sub_settings()

@router.post("/api/mpv/sub-settings")
def api_mpv_sub_settings_apply(b: SubSettingsBody, user: str = Depends(auth.require_user)):
    return mpv.apply_sub_settings(b.model_dump(exclude_none=True))


# --- subtitle finder ---------------------------------------------------------
@router.post("/api/files/subtitles/find")
def api_sub_find(b: SubtitleFindBody, user: str = Depends(auth.require_user)):
    try:
        results = subtitles.search(b.path, b.language)
        existing = subtitles.list_existing(b.path)
        return {"results": results, "existing": existing}
    except subtitles.SubtitleError as e:
        raise HTTPException(status_code=e.code, detail=e.message)

@router.post("/api/files/subtitles/download")
def api_sub_download(b: SubtitleFindBody, user: str = Depends(auth.require_user)):
    try:
        path = subtitles.download_best(b.path, b.language)
        return {"ok": bool(path), "srt_path": path}
    except subtitles.SubtitleError as e:
        raise HTTPException(status_code=e.code, detail=e.message)

@router.post("/api/files/subtitles/creds")
def api_sub_creds(b: SubCredBody, user: str = Depends(auth.require_user)):
    subtitles.save_creds(b.username, b.password)
    return {"ok": True}

@router.get("/api/files/subtitles/existing")
def api_sub_existing(path: str = Query(...), user: str = Depends(auth.require_user)):
    return {"existing": subtitles.list_existing(path)}


# --- playback over HDMI ------------------------------------------------------
@router.post("/api/files/play")
def api_play(b: PathBody, user: str = Depends(auth.require_user)):
    return _guard(files.play, b.path)

@router.post("/api/files/stop")
def api_stop(user: str = Depends(auth.require_user)):
    return _guard(files.stop)
