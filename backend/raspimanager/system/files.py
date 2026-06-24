"""File manager backend: sandboxed CRUD over a few roots, plus 'play over HDMI'.

The web UI runs as root, so access is restricted to ALLOWED_ROOTS (the user's
home and removable-media mount points). Every path is realpath-resolved and must
land inside one of those roots, which defeats `..` traversal and symlink escapes.

'Play over HDMI' is delegated to fb-menu via its command FIFO (/run/fb-menu.cmd),
so the on-screen menu owns the display and the TV remote keeps controlling
playback — the web UI never spawns its own player.
"""
from __future__ import annotations

import json
import os
import shutil
import subprocess
import threading
from pathlib import Path

ALLOWED_ROOTS = [Path("/home/andrija"), Path("/media"), Path("/mnt")]
CMD_FIFO = "/run/fb-menu.cmd"
MOUNT_HELPER = "/usr/local/bin/fb-mount-usb"
MAX_EDIT_BYTES = 2 * 1024 * 1024  # only edit text files up to 2 MiB
FAVOURITES_FILE = Path("/var/lib/raspimanager/file-favourites.json")

VIDEO_EXTS = {
    ".mp4", ".mkv", ".avi", ".mov", ".m4v", ".webm", ".ts", ".m2ts",
    ".wmv", ".flv", ".mpg", ".mpeg", ".vob",
}


class FileError(Exception):
    def __init__(self, message: str, code: int = 400):
        super().__init__(message)
        self.message = message
        self.code = code


# --- sandbox helpers ---------------------------------------------------------
def _real_roots() -> list[Path]:
    return [Path(os.path.realpath(r)) for r in ALLOWED_ROOTS]


def _check_under_root(p: Path) -> Path:
    for root in _real_roots():
        try:
            p.relative_to(root)
            return p
        except ValueError:
            continue
    raise FileError("Path is outside the allowed area", 403)


def resolve(path: str) -> Path:
    """Resolve an existing path and confirm it is inside an allowed root."""
    if not path:
        raise FileError("Missing path")
    p = Path(os.path.realpath(path))
    return _check_under_root(p)


def _safe_name(name: str) -> str:
    if not name or "/" in name or "\0" in name or name in (".", ".."):
        raise FileError("Invalid name")
    return name


def _resolve_new(parent: str, name: str) -> Path:
    """Resolve parent (must exist + be allowed) and return parent/name (allowed)."""
    par = resolve(parent)
    if not par.is_dir():
        raise FileError("Parent is not a directory")
    target = Path(os.path.realpath(par / _safe_name(name)))
    return _check_under_root(target)


# --- listing -----------------------------------------------------------------
def _entry(p: Path) -> dict:
    try:
        st = p.stat()
        is_dir = p.is_dir()
        return {
            "name": p.name,
            "path": str(p),
            "is_dir": is_dir,
            "size": 0 if is_dir else st.st_size,
            "mtime": int(st.st_mtime),
            "is_video": (not is_dir) and p.suffix.lower() in VIDEO_EXTS,
        }
    except OSError:
        return {"name": p.name, "path": str(p), "is_dir": False,
                "size": 0, "mtime": 0, "is_video": False}


def list_dir(path: str) -> dict:
    p = resolve(path)
    if not p.is_dir():
        raise FileError("Not a directory")
    # Auto-mount USB drives when browsing /media so they show up.
    if str(p) == "/media" or str(p).startswith("/media/"):
        try:
            subprocess.run([MOUNT_HELPER], timeout=10,
                           stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        except Exception:
            pass
    entries = []
    try:
        for child in p.iterdir():
            if child.name.startswith("."):
                continue
            entries.append(_entry(child))
    except PermissionError:
        raise FileError("Permission denied", 403)
    entries.sort(key=lambda e: (not e["is_dir"], e["name"].lower()))
    return {"path": str(p), "entries": entries, "roots": [str(r) for r in ALLOWED_ROOTS]}


# --- read / write text -------------------------------------------------------
def read_text(path: str) -> dict:
    p = resolve(path)
    if not p.is_file():
        raise FileError("Not a file")
    if p.stat().st_size > MAX_EDIT_BYTES:
        raise FileError("File too large to edit", 413)
    try:
        return {"path": str(p), "content": p.read_text(errors="replace")}
    except Exception as e:
        raise FileError(f"Cannot read file: {e}")


def write_text(path: str, content: str) -> dict:
    if not Path(path).exists():
        raise FileError("File does not exist")
    p = resolve(path)
    p.write_text(content)
    return {"ok": True, "path": str(p)}


# --- create / rename / move / copy / delete ----------------------------------
def mkdir(parent: str, name: str) -> dict:
    target = _resolve_new(parent, name)
    target.mkdir(parents=False, exist_ok=False)
    return {"ok": True, "path": str(target)}


def new_file(parent: str, name: str) -> dict:
    target = _resolve_new(parent, name)
    if target.exists():
        raise FileError("Already exists", 409)
    target.touch()
    return {"ok": True, "path": str(target)}


def rename(path: str, new_name: str) -> dict:
    p = resolve(path)
    target = _check_under_root(Path(os.path.realpath(p.parent / _safe_name(new_name))))
    if target.exists():
        raise FileError("A file with that name already exists", 409)
    p.rename(target)
    return {"ok": True, "path": str(target)}


def move(src: str, dst_dir: str) -> dict:
    s = resolve(src)
    d = resolve(dst_dir)
    if not d.is_dir():
        raise FileError("Destination is not a directory")
    target = _check_under_root(Path(os.path.realpath(d / s.name)))
    if target.exists():
        raise FileError("Destination already has an item with that name", 409)
    shutil.move(str(s), str(target))
    return {"ok": True, "path": str(target)}


def copy(src: str, dst_dir: str) -> dict:
    s = resolve(src)
    d = resolve(dst_dir)
    if not d.is_dir():
        raise FileError("Destination is not a directory")
    target = _check_under_root(Path(os.path.realpath(d / s.name)))
    if target.exists():
        raise FileError("Destination already has an item with that name", 409)
    if s.is_dir():
        shutil.copytree(str(s), str(target))
    else:
        shutil.copy2(str(s), str(target))
    return {"ok": True, "path": str(target)}


def delete(paths: list[str]) -> dict:
    removed = []
    roots = {str(r) for r in _real_roots()}
    for path in paths:
        p = resolve(path)
        if str(p) in roots:
            raise FileError("Refusing to delete a root directory", 403)
        if p.is_dir():
            shutil.rmtree(p)
        else:
            p.unlink()
        removed.append(str(p))
    return {"ok": True, "removed": removed}


def save_upload(parent: str, filename: str, fileobj) -> dict:
    target = _resolve_new(parent, os.path.basename(filename))
    with open(target, "wb") as f:
        shutil.copyfileobj(fileobj, f)
    return {"ok": True, "path": str(target)}


# --- playback over HDMI (delegated to fb-menu) -------------------------------
def _send_cmd(line: str) -> None:
    try:
        fd = os.open(CMD_FIFO, os.O_WRONLY | os.O_NONBLOCK)
    except FileNotFoundError:
        raise FileError("The on-screen menu is not running", 503)
    except OSError:
        # ENXIO: FIFO exists but no reader (menu not running / AirPlay streaming)
        raise FileError("Can't reach the on-screen menu (is AirPlay streaming?)", 503)
    try:
        os.write(fd, line.encode())
    finally:
        os.close(fd)


def play(path: str) -> dict:
    p = resolve(path)
    if not p.is_file():
        raise FileError("Not a file")
    if p.suffix.lower() not in VIDEO_EXTS:
        raise FileError("Not a recognised video file")
    _send_cmd(f"play {p}\n")
    return {"ok": True, "playing": str(p)}


def stop() -> dict:
    _send_cmd("stop\n")
    return {"ok": True}


# --- USB write-mode toggle ----------------------------------------------------

def mount_info(path: str) -> dict:
    """Return mount source and options for a path."""
    p = resolve(path)
    r = subprocess.run(
        ["findmnt", "-rno", "SOURCE,OPTIONS", str(p)],
        capture_output=True, text=True,
    )
    if r.returncode != 0 or not r.stdout.strip():
        return {"source": None, "writable": False}
    parts = r.stdout.strip().split(None, 1)
    opts = parts[1] if len(parts) > 1 else ""
    writable = any(o.strip() == "rw" for o in opts.split(","))
    return {"source": parts[0], "writable": writable, "options": opts}


def remount(path: str, writable: bool) -> dict:
    """Remount a /media/* path rw or ro. Requires root."""
    p = resolve(path)
    if not str(p).startswith("/media/"):
        raise FileError("Can only toggle write mode on /media/ mounts", 403)
    if not p.is_dir():
        raise FileError("Not a directory")
    mode = "rw" if writable else "ro"
    r = subprocess.run(
        ["mount", "-o", f"remount,{mode}", str(p)],
        capture_output=True, text=True,
    )
    if r.returncode != 0:
        raise FileError(f"Remount failed: {(r.stderr or r.stdout).strip()}")
    return {"ok": True, "path": str(p), "writable": writable}


# --- favourites ---------------------------------------------------------------
_fav_lock = threading.Lock()


def _fav_read() -> list[dict]:
    try:
        return json.loads(FAVOURITES_FILE.read_text())
    except (OSError, json.JSONDecodeError):
        return []


def _fav_write(favs: list[dict]) -> None:
    FAVOURITES_FILE.parent.mkdir(parents=True, exist_ok=True)
    tmp = FAVOURITES_FILE.with_suffix(".tmp")
    tmp.write_text(json.dumps(favs, indent=2))
    tmp.replace(FAVOURITES_FILE)


def list_favourites() -> list[dict]:
    with _fav_lock:
        favs = _fav_read()
    # Filter out any paths that no longer exist (unmounted drives etc.)
    return [f for f in favs if Path(f["path"]).exists()]


def add_favourite(path: str, label: str | None) -> list[dict]:
    p = resolve(path)
    if not p.is_dir():
        raise FileError("Only directories can be saved as favourites")
    entry = {"path": str(p), "label": label.strip() if label else p.name}
    with _fav_lock:
        favs = _fav_read()
        if any(f["path"] == entry["path"] for f in favs):
            return [f for f in favs if Path(f["path"]).exists()]
        favs.append(entry)
        _fav_write(favs)
    return [f for f in favs if Path(f["path"]).exists()]


def remove_favourite(path: str) -> list[dict]:
    real = str(Path(os.path.realpath(path)))
    with _fav_lock:
        favs = [f for f in _fav_read() if f["path"] != real]
        _fav_write(favs)
    return [f for f in favs if Path(f["path"]).exists()]
