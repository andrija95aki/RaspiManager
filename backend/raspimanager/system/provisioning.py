"""Apply the wizard's choices to the OS: create the sudo user + set hostname.

After this succeeds, state flips to provisioned and the device reboots into
dashboard mode on the chosen network.
"""
from __future__ import annotations

import logging
import os
import re
import subprocess

from ..config import settings
from ..platform import run

log = logging.getLogger("raspimanager.provisioning")

# Linux usernames: lowercase start, then lowercase/digits/_/-, max 32.
_USERNAME_RE = re.compile(r"^[a-z][a-z0-9_-]{0,31}$")


def validate_username(username: str) -> tuple[bool, str]:
    if not _USERNAME_RE.match(username or ""):
        return False, (
            "Username must start with a lowercase letter and contain only "
            "lowercase letters, digits, '-' or '_' (max 32 chars)."
        )
    return True, ""


def validate_password(password: str) -> tuple[bool, str]:
    if len(password or "") < 8:
        return False, "Password must be at least 8 characters."
    return True, ""


def hostname_for(username: str) -> str:
    return f"raspi-{username}"


def create_sudo_user(username: str, password: str) -> tuple[bool, str]:
    """Create (or update) a Linux user with sudo and the given password."""
    if settings.dev_mode:
        log.info("[dev] would create sudo user %s", username)
        return True, f"[dev] user {username} created"

    if not run(["id", username]).ok:
        res = run(["useradd", "-m", "-s", "/bin/bash", username], mutating=True)
        if not res.ok:
            return False, f"useradd failed: {res.stderr.strip()}"

    # Set the password via chpasswd, which reads "user:password" on stdin.
    try:
        subprocess.run(
            ["chpasswd"],
            input=f"{username}:{password}".encode(),
            check=True,
            capture_output=True,
        )
    except subprocess.CalledProcessError as exc:
        return False, f"chpasswd failed: {exc.stderr.decode().strip()}"

    run(["usermod", "-aG", "sudo", username], mutating=True)
    _write_sudoers(username)
    return True, f"User {username} created with sudo access."


def _write_sudoers(username: str) -> None:
    path = f"/etc/sudoers.d/010-raspimanager-{username}"
    try:
        with open(path, "w") as fh:
            fh.write(f"{username} ALL=(ALL) NOPASSWD:ALL\n")
        os.chmod(path, 0o440)
    except OSError as exc:
        log.warning("could not write sudoers: %s", exc)


def set_hostname(hostname: str) -> tuple[bool, str]:
    res = run(
        ["hostnamectl", "set-hostname", hostname],
        mutating=True,
        fake_stdout=f"[dev] would set hostname {hostname}",
    )
    if not settings.dev_mode:
        _update_etc_hosts(hostname)
    return res.ok, hostname


def _update_etc_hosts(hostname: str) -> None:
    try:
        with open("/etc/hosts") as fh:
            lines = [
                f"127.0.1.1\t{hostname}\n" if line.startswith("127.0.1.1") else line
                for line in fh
            ]
        with open("/etc/hosts", "w") as fh:
            fh.writelines(lines)
    except OSError as exc:
        log.warning("could not update /etc/hosts: %s", exc)
