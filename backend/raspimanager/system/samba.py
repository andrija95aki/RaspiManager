"""Samba (SMB) share management.

Configures smbd to serve /media (external drives) and ~/Videos as read-only
guest shares — no password needed. Works with macOS Finder (Connect to Server
→ smb://raspi-andrija.local/) and the iOS Files app.

Write mode for a share can be toggled; the drive must already be remounted rw
(see system/files.py:remount) before writes will actually succeed.
"""
from __future__ import annotations

import logging
import subprocess
from pathlib import Path

log = logging.getLogger("raspimanager.samba")

SMB_CONF = Path("/etc/samba/smb.conf")
SMB_CONF_BACKUP = Path("/etc/samba/smb.conf.raspimanager-orig")


class SambaError(Exception):
    def __init__(self, message: str, code: int = 400):
        super().__init__(message)
        self.message = message
        self.code = code


def _run(*cmd: str) -> tuple[bool, str]:
    r = subprocess.run(list(cmd), capture_output=True, text=True)
    return r.returncode == 0, (r.stdout + r.stderr).strip()


def status() -> dict:
    ok, _ = _run("systemctl", "is-active", "--quiet", "smbd")
    shares = []
    if SMB_CONF.exists():
        import configparser
        cp = configparser.RawConfigParser()
        try:
            cp.read(SMB_CONF)
            for section in cp.sections():
                if section.lower() == "global":
                    continue
                shares.append({
                    "name": section,
                    "path": cp.get(section, "path", fallback=""),
                    "read_only": cp.get(section, "read only", fallback="yes") == "yes",
                    "guest": cp.get(section, "guest ok", fallback="no") == "yes",
                })
        except Exception:
            pass
    return {"running": ok, "shares": shares}


def _write_conf(shares: list[dict]) -> None:
    lines = [
        "[global]",
        "   workgroup = WORKGROUP",
        "   server string = RaspiManager",
        "   dns proxy = no",
        "   log file = /var/log/samba/log.%m",
        "   max log size = 50",
        "   server role = standalone server",
        "   map to guest = bad user",
        "   usershare allow guests = yes",
        "   ntlm auth = yes",
        "",
    ]
    for s in shares:
        ro = "yes" if s.get("read_only", True) else "no"
        lines += [
            f"[{s['name']}]",
            f"   comment = {s.get('comment', s['name'])}",
            f"   path = {s['path']}",
            "   browseable = yes",
            f"   read only = {ro}",
            "   guest ok = yes",
            "   force user = root",
            "",
        ]
    SMB_CONF.write_text("\n".join(lines))


DEFAULT_SHARES = [
    {"name": "media",  "path": "/media",             "comment": "External Drives", "read_only": True},
    {"name": "videos", "path": "/home/andrija/Videos","comment": "Videos",          "read_only": True},
    {"name": "home",   "path": "/home/andrija",       "comment": "Home",            "read_only": True},
]


def enable(shares: list[dict] | None = None) -> dict:
    if not SMB_CONF_BACKUP.exists() and SMB_CONF.exists():
        SMB_CONF_BACKUP.write_bytes(SMB_CONF.read_bytes())
    _write_conf(shares or DEFAULT_SHARES)
    ok1, _ = _run("systemctl", "enable", "--now", "smbd")
    ok2, _ = _run("systemctl", "restart", "smbd")
    ok3, _ = _run("systemctl", "enable", "--now", "nmbd")
    _run("systemctl", "restart", "nmbd")
    return {"ok": ok1 or ok2, "status": status()}


def disable() -> dict:
    _run("systemctl", "stop", "smbd")
    _run("systemctl", "stop", "nmbd")
    _run("systemctl", "disable", "smbd")
    _run("systemctl", "disable", "nmbd")
    return {"ok": True, "status": status()}


def set_share_writable(share_name: str, writable: bool) -> dict:
    import configparser
    cp = configparser.RawConfigParser()
    if not SMB_CONF.exists():
        raise SambaError("Samba not configured yet")
    cp.read(SMB_CONF)
    if share_name not in cp.sections():
        raise SambaError(f"Share '{share_name}' not found")
    cp.set(share_name, "read only", "no" if writable else "yes")
    with open(SMB_CONF, "w") as f:
        cp.write(f)
    _run("systemctl", "reload", "smbd")
    return {"ok": True}
