"""Torrent backend: a thin client over the qBittorrent-nox WebAPI (v2).

qbittorrent-nox runs as a localhost-only service (127.0.0.1:8080) with WebUI auth
bypassed for localhost, so raspimanager (also local, and itself auth-gated) can
drive it without credentials. Each torrent lands in its own directory because the
global content layout is set to "Subfolder".

API ref: https://github.com/qbittorrent/qBittorrent/wiki/WebUI-API-(qBittorrent-5.0)
"""
from __future__ import annotations

import json
import urllib.parse
import urllib.request

QBT = "http://127.0.0.1:8080/api/v2"
TIMEOUT = 8


class TorrentError(Exception):
    def __init__(self, message: str, code: int = 400):
        super().__init__(message)
        self.message = message
        self.code = code


def _req(path: str, data: dict | None = None, raw: bool = False):
    url = f"{QBT}/{path}"
    body = urllib.parse.urlencode(data).encode() if data is not None else None
    req = urllib.request.Request(url, data=body, method="POST" if data is not None else "GET")
    try:
        with urllib.request.urlopen(req, timeout=TIMEOUT) as r:
            payload = r.read()
    except urllib.error.HTTPError as e:
        raise TorrentError(f"qBittorrent: {e.code} {e.reason}", 400)
    except (urllib.error.URLError, OSError):
        raise TorrentError("qBittorrent service is not reachable", 503)
    if raw:
        return payload.decode(errors="replace")
    if not payload:
        return None
    try:
        return json.loads(payload)
    except ValueError:
        return payload.decode(errors="replace")


# --- API-version-tolerant start/stop ----------------------------------------
def _post_either(primary: str, fallback: str, data: dict):
    try:
        return _req(primary, data)
    except TorrentError as e:
        if e.code in (400, 404):     # method renamed across qBit versions
            return _req(fallback, data)
        raise


# --- listing -----------------------------------------------------------------
def list_torrents() -> dict:
    items = _req("torrents/info") or []
    out = []
    for t in items:
        out.append({
            "hash": t.get("hash"),
            "name": t.get("name"),
            "state": t.get("state"),
            "progress": round(t.get("progress", 0) * 100, 1),
            "size": t.get("size", 0),
            "downloaded": t.get("downloaded", 0),
            "uploaded": t.get("uploaded", 0),
            "dlspeed": t.get("dlspeed", 0),
            "upspeed": t.get("upspeed", 0),
            "dl_limit": t.get("dl_limit", 0),
            "up_limit": t.get("up_limit", 0),
            "eta": t.get("eta", 0),
            "num_seeds": t.get("num_seeds", 0),
            "num_leechs": t.get("num_leechs", 0),
            "ratio": round(t.get("ratio", 0), 2),
            "save_path": t.get("save_path", ""),
            "added_on": t.get("added_on", 0),
        })
    out.sort(key=lambda x: x.get("added_on", 0), reverse=True)
    g = _req("transfer/info") or {}
    return {
        "torrents": out,
        "global": {
            "dlspeed": g.get("dl_info_speed", 0),
            "upspeed": g.get("up_info_speed", 0),
            "dl_limit": g.get("dl_rate_limit", 0),
            "up_limit": g.get("up_rate_limit", 0),
        },
        "save_path": get_save_path(),
    }


# --- add ----------------------------------------------------------------------
def add_magnet(magnet: str, savepath: str | None = None) -> dict:
    if not magnet or not (magnet.startswith("magnet:") or magnet.startswith("http")):
        raise TorrentError("Provide a magnet link (or http .torrent URL)")
    data = {"urls": magnet}
    if savepath:
        data["savepath"] = savepath
    res = _req("torrents/add", data, raw=True)
    if isinstance(res, str) and res.strip() and res.strip().lower() != "ok.":
        raise TorrentError(f"qBittorrent rejected the link: {res.strip()}")
    return {"ok": True}


# --- per-torrent control ------------------------------------------------------
def pause(h: str) -> dict:
    _post_either("torrents/stop", "torrents/pause", {"hashes": h})
    return {"ok": True}

def resume(h: str) -> dict:
    _post_either("torrents/start", "torrents/resume", {"hashes": h})
    return {"ok": True}

def delete(h: str, delete_files: bool) -> dict:
    _req("torrents/delete", {"hashes": h, "deleteFiles": "true" if delete_files else "false"})
    return {"ok": True}

def recheck(h: str) -> dict:
    _req("torrents/recheck", {"hashes": h})
    return {"ok": True}

def set_torrent_limits(h: str, dl: int | None, up: int | None) -> dict:
    # limits are bytes/s; 0 = unlimited
    if dl is not None:
        _req("torrents/setDownloadLimit", {"hashes": h, "limit": int(dl)})
    if up is not None:
        _req("torrents/setUploadLimit", {"hashes": h, "limit": int(up)})
    return {"ok": True}


# --- global speed limits ------------------------------------------------------
def set_global_limits(dl: int | None, up: int | None) -> dict:
    if dl is not None:
        _req("transfer/setDownloadLimit", {"limit": int(dl)})
    if up is not None:
        _req("transfer/setUploadLimit", {"limit": int(up)})
    return {"ok": True}


# --- file selection -----------------------------------------------------------
def files(h: str) -> dict:
    items = _req(f"torrents/files?hash={urllib.parse.quote(h)}") or []
    out = [{
        "index": f.get("index", i),
        "name": f.get("name", ""),
        "size": f.get("size", 0),
        "progress": round(f.get("progress", 0) * 100, 1),
        "priority": f.get("priority", 1),     # 0=skip 1=normal 6=high 7=max
    } for i, f in enumerate(items)]
    return {"files": out}

def set_file_priority(h: str, ids: list[int], priority: int) -> dict:
    if priority not in (0, 1, 6, 7):
        raise TorrentError("Invalid priority")
    id_str = "|".join(str(int(i)) for i in ids)
    # NB: filePrio takes a singular `hash` (not `hashes` like the other endpoints).
    _req("torrents/filePrio", {"hash": h, "id": id_str, "priority": priority})
    return {"ok": True}


# --- default download dir (applies to all future torrents) -------------------
def get_save_path() -> str:
    prefs = _req("app/preferences") or {}
    return prefs.get("save_path", "")

def set_save_path(path: str) -> dict:
    if not path or not path.startswith("/"):
        raise TorrentError("Provide an absolute path")
    _req("app/setPreferences", {"json": json.dumps({"save_path": path})})
    return {"ok": True, "save_path": path}


def ensure_config() -> None:
    """Set the one-time global preferences we rely on (idempotent)."""
    _req("app/setPreferences", {"json": json.dumps({"torrent_content_layout": "Subfolder"})})
