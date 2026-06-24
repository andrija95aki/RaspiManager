"""mpv JSON IPC helper.

fb-menu spawns mpv and exposes its IPC socket at /run/mpv.sock. This module
lets the web backend query and control the current playback: pause state,
subtitle delay, current file, etc.
"""
from __future__ import annotations

import json
import socket
import threading

MPV_SOCK = "/run/mpv.sock"
_lock = threading.Lock()
_req_id = 0


def _cmd(cmd: list, timeout: float = 2.0) -> dict:
    global _req_id
    with _lock:
        _req_id += 1
        rid = _req_id
    msg = json.dumps({"command": cmd, "request_id": rid}) + "\n"
    try:
        sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
        sock.settimeout(timeout)
        sock.connect(MPV_SOCK)
        sock.sendall(msg.encode())
        buf = b""
        while True:
            chunk = sock.recv(4096)
            if not chunk:
                break
            buf += chunk
            for line in buf.split(b"\n"):
                line = line.strip()
                if not line:
                    continue
                try:
                    obj = json.loads(line)
                    if obj.get("request_id") == rid:
                        sock.close()
                        return obj
                except json.JSONDecodeError:
                    pass
    except OSError:
        pass
    return {}


def _get(prop: str):
    r = _cmd(["get_property", prop])
    if r.get("error") == "success":
        return r.get("data")
    return None


def status() -> dict:
    """Return current mpv state. `running` is False when mpv is not open."""
    path = _get("path")
    if path is None:
        return {"running": False, "paused": True, "sub_delay": 0.0, "path": None}
    paused = _get("pause")
    delay = _get("sub-delay") or 0.0
    pos = _get("time-pos")
    dur = _get("duration")
    return {
        "running": True,
        "paused": bool(paused),
        "sub_delay": round(float(delay), 3),
        "path": path,
        "position": round(float(pos), 1) if pos is not None else None,
        "duration": round(float(dur), 1) if dur is not None else None,
    }


def set_sub_delay(seconds: float) -> dict:
    seconds = max(-30.0, min(30.0, round(float(seconds), 3)))
    r = _cmd(["set_property", "sub-delay", seconds])
    ok = r.get("error") == "success"
    return {"ok": ok, "sub_delay": seconds}


def adjust_sub_delay(delta: float) -> dict:
    current = _get("sub-delay") or 0.0
    return set_sub_delay(float(current) + delta)


def pause_toggle() -> dict:
    paused = _get("pause")
    new = not bool(paused)
    _cmd(["set_property", "pause", new])
    return {"paused": new}


# --- subtitle tracks ---------------------------------------------------------

def sub_tracks() -> list[dict]:
    """All subtitle tracks in the current file (embedded + external)."""
    tracks = _get("track-list") or []
    result = []
    for t in tracks:
        if t.get("type") != "sub":
            continue
        fname = t.get("external-filename", "")
        result.append({
            "id": t.get("id"),
            "selected": bool(t.get("selected")),
            "lang": t.get("lang") or "",
            "title": t.get("title") or "",
            "external": bool(t.get("external")),
            "filename": fname.split("/")[-1] if fname else "",
            "codec": t.get("codec") or "",
        })
    return result


def set_sid(track_id) -> dict:
    """Select a subtitle track by numeric ID, or pass 'no' to disable subs."""
    val: str | int = "no" if track_id in ("no", None, 0, "0") else int(track_id)
    r = _cmd(["set_property", "sid", val])
    return {"ok": r.get("error") == "success", "sid": val}


# --- subtitle style settings -------------------------------------------------

# Default values as mpv returns them
_SUB_DEFAULTS = {
    "scale": 1.0,
    "color": "#FFFFFFFF",         # opaque white  (#AARRGGBB)
    "back_color": "#00000000",    # fully transparent
    "border_color": "#FF000000",  # opaque black
    "border_size": 3.0,
    "pos": 100,                   # 0=top … 100=default … 150=bottom
    "bold": False,
    "italic": False,
    "delay": 0.0,
}

_PROP_MAP = {
    "scale":        "sub-scale",
    "color":        "sub-color",
    "back_color":   "sub-back-color",
    "border_color": "sub-border-color",
    "border_size":  "sub-border-size",
    "pos":          "sub-pos",
    "bold":         "sub-bold",
    "italic":       "sub-italic",
    "delay":        "sub-delay",
}


def _mpv_color(css: str, alpha_pct: int = 100) -> str:
    """Convert #RRGGBB + alpha-percent to mpv's #AARRGGBB format."""
    css = css.lstrip("#")
    if len(css) != 6:
        return css  # pass through if already in mpv format
    aa = format(round(alpha_pct * 255 / 100), "02X")
    return f"#{aa}{css.upper()}"


def sub_settings() -> dict:
    """Return current subtitle style settings, including track list."""
    settings: dict = {}
    for key, prop in _PROP_MAP.items():
        val = _get(prop)
        settings[key] = val if val is not None else _SUB_DEFAULTS.get(key)
    settings["sid"] = _get("sid")
    settings["tracks"] = sub_tracks()
    return settings


def apply_sub_settings(settings: dict) -> dict:
    """Apply a partial or full subtitle settings dict."""
    for key, prop in _PROP_MAP.items():
        if key not in settings:
            continue
        val = settings[key]
        # Colors arrive as {color: "#RRGGBB", color_alpha: 0-100}
        if key in ("color", "back_color", "border_color"):
            alpha_key = f"{key}_alpha"
            alpha = int(settings.get(alpha_key, 100))
            val = _mpv_color(str(val), alpha)
        r = _cmd(["set_property", prop, val])
        if r.get("error") != "success":
            pass  # non-fatal: mpv may reject some props if no file is loaded
    if "sid" in settings:
        set_sid(settings["sid"])
    return {"ok": True}
