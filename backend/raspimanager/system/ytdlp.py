"""yt-dlp download manager.

Wraps the system yt-dlp binary, tracks active downloads by job ID, and
streams progress as newline-delimited JSON for the WebSocket endpoint.
"""
from __future__ import annotations

import asyncio
import json
import logging
import os
import re
import threading
import time
import uuid
from pathlib import Path
from typing import Callable

log = logging.getLogger("raspimanager.ytdlp")

YTDLP_BIN = "/usr/bin/yt-dlp"
DEFAULT_DEST = "/home/andrija/Videos"

_jobs: dict[str, dict] = {}
_lock = threading.Lock()


class YtdlpError(Exception):
    def __init__(self, message: str, code: int = 400):
        super().__init__(message)
        self.message = message
        self.code = code


def list_jobs() -> list[dict]:
    with _lock:
        return list(_jobs.values())


def cancel(job_id: str) -> dict:
    with _lock:
        job = _jobs.get(job_id)
    if not job:
        raise YtdlpError("Job not found", 404)
    proc: asyncio.subprocess.Process | None = job.get("_proc")
    if proc and proc.returncode is None:
        try:
            proc.terminate()
        except Exception:
            pass
    with _lock:
        if job_id in _jobs:
            _jobs[job_id]["status"] = "cancelled"
    return {"ok": True}


def _public(job: dict) -> dict:
    return {k: v for k, v in job.items() if not k.startswith("_")}


async def start(
    url: str,
    dest: str | None = None,
    audio_only: bool = False,
    quality: str = "best",
) -> str:
    """Start a download, return job_id."""
    dest_dir = Path(dest or DEFAULT_DEST)
    dest_dir.mkdir(parents=True, exist_ok=True)

    job_id = str(uuid.uuid4())[:8]
    job: dict = {
        "id": job_id,
        "url": url,
        "dest": str(dest_dir),
        "status": "starting",
        "title": url,
        "percent": 0.0,
        "speed": "",
        "eta": "",
        "started": int(time.time()),
        "finished": None,
        "error": None,
        "_proc": None,
    }
    with _lock:
        _jobs[job_id] = job

    asyncio.create_task(_run(job_id, url, dest_dir, audio_only, quality))
    return job_id


async def _run(
    job_id: str,
    url: str,
    dest_dir: Path,
    audio_only: bool,
    quality: str,
) -> None:
    outtmpl = str(dest_dir / "%(title)s.%(ext)s")
    cmd = [
        YTDLP_BIN,
        "--no-playlist",
        "--newline",
        "--progress-template", "%(progress._percent_str)s|%(progress._speed_str)s|%(progress._eta_str)s|%(info.title)s",
        "-o", outtmpl,
    ]
    if audio_only:
        cmd += ["-x", "--audio-format", "mp3"]
    else:
        if quality == "1080p":
            cmd += ["-f", "bestvideo[height<=1080]+bestaudio/best[height<=1080]"]
        elif quality == "720p":
            cmd += ["-f", "bestvideo[height<=720]+bestaudio/best[height<=720]"]
        else:
            cmd += ["-f", "bestvideo+bestaudio/best"]
    cmd += ["--merge-output-format", "mkv", url]

    try:
        proc = await asyncio.create_subprocess_exec(
            *cmd,
            stdout=asyncio.subprocess.PIPE,
            stderr=asyncio.subprocess.STDOUT,
        )
        with _lock:
            _jobs[job_id]["_proc"] = proc
            _jobs[job_id]["status"] = "downloading"

        async for raw in proc.stdout:
            line = raw.decode(errors="replace").strip()
            _parse_progress(job_id, line)

        await proc.wait()
        with _lock:
            job = _jobs.get(job_id, {})
            if job.get("status") not in ("cancelled",):
                job["status"] = "done" if proc.returncode == 0 else "error"
                if proc.returncode != 0:
                    job["error"] = f"Exit code {proc.returncode}"
                job["finished"] = int(time.time())
                job["percent"] = 100.0 if proc.returncode == 0 else job.get("percent", 0)
    except Exception as e:
        log.exception("yt-dlp job %s failed", job_id)
        with _lock:
            if job_id in _jobs:
                _jobs[job_id]["status"] = "error"
                _jobs[job_id]["error"] = str(e)


def _parse_progress(job_id: str, line: str) -> None:
    # Our progress template: percent|speed|eta|title
    parts = line.split("|", 3)
    with _lock:
        job = _jobs.get(job_id)
        if not job:
            return
        if len(parts) == 4:
            pct_str, speed, eta, title = parts
            try:
                pct = float(re.sub(r"[^0-9.]", "", pct_str))
                job["percent"] = pct
            except ValueError:
                pass
            job["speed"] = speed.strip()
            job["eta"] = eta.strip()
            if title.strip():
                job["title"] = title.strip()
        elif line.startswith("[download]"):
            job["status"] = "downloading"
        elif line.startswith("["):
            job["status"] = "processing"
