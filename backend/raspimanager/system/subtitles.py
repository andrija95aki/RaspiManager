"""Subtitle search and download via subliminal.

Searches OpenSubtitles and Podnapisi for subtitles matching a video file,
downloads the best match as a .srt alongside the video. No credentials are
required for basic anonymous search; OpenSubtitles credentials can be stored
in /var/lib/raspimanager/subtitle-creds.json to lift the anonymous quota limit.
"""
from __future__ import annotations

import json
import logging
import os
from pathlib import Path

log = logging.getLogger("raspimanager.subtitles")

CREDS_FILE = Path("/var/lib/raspimanager/subtitle-creds.json")

# Providers that work anonymously (opensubtitles needs credentials for best results)
DEFAULT_PROVIDERS = ["podnapisi", "opensubtitles"]


class SubtitleError(Exception):
    def __init__(self, message: str, code: int = 400):
        super().__init__(message)
        self.message = message
        self.code = code


def _creds() -> dict:
    try:
        return json.loads(CREDS_FILE.read_text())
    except (OSError, json.JSONDecodeError):
        return {}


def save_creds(username: str, password: str) -> None:
    CREDS_FILE.parent.mkdir(parents=True, exist_ok=True)
    CREDS_FILE.write_text(json.dumps({"username": username, "password": password}))
    try:
        CREDS_FILE.chmod(0o600)
    except OSError:
        pass


def _provider_configs() -> dict:
    c = _creds()
    if c.get("username"):
        return {"opensubtitles": {"username": c["username"], "password": c["password"]}}
    return {}


def search(video_path: str, language: str = "eng") -> list[dict]:
    """Return a list of matching subtitles (not yet downloaded). Thread-safe."""
    from babelfish import Language
    import subliminal

    p = Path(video_path)
    if not p.is_file():
        raise SubtitleError("Video file not found")
    if not p.suffix.lower() in {
        ".mp4", ".mkv", ".avi", ".mov", ".m4v", ".webm", ".ts",
        ".m2ts", ".wmv", ".flv", ".mpg", ".mpeg", ".vob",
    }:
        raise SubtitleError("Not a recognised video file")

    try:
        lang = Language(language)
    except Exception:
        raise SubtitleError(f"Unknown language code: {language}")

    try:
        video = subliminal.scan_video(str(p))
        configs = _provider_configs()
        with subliminal.ProviderPool(providers=DEFAULT_PROVIDERS,
                                     provider_configs=configs) as pool:
            subs = pool.list_subtitles(video, {lang})
        results = []
        for s in subs:
            results.append({
                "id": s.id,
                "provider": s.provider_name,
                "language": str(s.language),
                "release": getattr(s, "release", "") or "",
                "download_count": getattr(s, "download_count", 0) or 0,
                "rating": getattr(s, "rating", 0) or 0,
                "hi": bool(getattr(s, "hearing_impaired", False)),
            })
        # Sort by download count descending as a quality proxy
        results.sort(key=lambda x: x["download_count"], reverse=True)
        return results
    except Exception as e:
        log.warning("subtitle search failed: %s", e)
        raise SubtitleError(f"Search failed: {e}")


def download_best(video_path: str, language: str = "eng") -> str | None:
    """Find and download the best matching subtitle. Returns the .srt path or None."""
    from babelfish import Language
    import subliminal

    p = Path(video_path)
    if not p.is_file():
        raise SubtitleError("Video file not found")

    try:
        lang = Language(language)
        video = subliminal.scan_video(str(p))
        configs = _provider_configs()
        with subliminal.ProviderPool(providers=DEFAULT_PROVIDERS,
                                     provider_configs=configs) as pool:
            subs = pool.download_best_subtitles([video], {lang})
        if video not in subs or not subs[video]:
            return None
        subliminal.save_subtitles(video, subs[video], directory=str(p.parent))
        srt = p.with_suffix(".srt")
        return str(srt) if srt.exists() else None
    except Exception as e:
        log.warning("subtitle download failed: %s", e)
        raise SubtitleError(f"Download failed: {e}")


def list_existing(video_path: str) -> list[str]:
    """Return any .srt/.ass/.sub files already next to the video."""
    p = Path(video_path)
    stem = p.stem
    exts = {".srt", ".ass", ".sub", ".ssa", ".vtt"}
    results = []
    for f in p.parent.iterdir():
        if f.stem.startswith(stem) and f.suffix.lower() in exts:
            results.append(str(f))
    return sorted(results)
