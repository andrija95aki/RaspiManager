"""Privileged-command helper with a dev-mode safety net.

On a real Pi this runs shell commands for real. In dev mode (e.g. on a laptop)
commands that would mutate the system are logged and faked instead, so the UI
can be built and exercised without bricking anything.
"""
from __future__ import annotations

import logging
import shlex
import subprocess
from dataclasses import dataclass

from .config import settings

log = logging.getLogger("raspimanager.platform")


@dataclass
class CmdResult:
    returncode: int
    stdout: str
    stderr: str

    @property
    def ok(self) -> bool:
        return self.returncode == 0


def run(
    cmd: list[str],
    *,
    mutating: bool = False,
    fake_stdout: str = "",
    timeout: float = 30.0,
) -> CmdResult:
    """Run a command.

    `mutating=True` marks commands that change system state. In dev mode those
    are not executed — we log and return `fake_stdout` so flows still complete.
    Read-only commands always run (harmless and useful even in dev).
    """
    printable = " ".join(shlex.quote(c) for c in cmd)
    if settings.dev_mode and mutating:
        log.info("[dev-mode] skipping mutating command: %s", printable)
        return CmdResult(0, fake_stdout, "")

    log.debug("exec: %s", printable)
    try:
        proc = subprocess.run(
            cmd, capture_output=True, text=True, timeout=timeout
        )
        return CmdResult(proc.returncode, proc.stdout, proc.stderr)
    except FileNotFoundError as exc:
        # e.g. `nmcli` absent on a dev laptop — treat as a soft failure.
        log.warning("command not found: %s (%s)", cmd[0], exc)
        return CmdResult(127, "", str(exc))
    except subprocess.TimeoutExpired:
        log.warning("command timed out: %s", printable)
        return CmdResult(124, "", "timeout")
