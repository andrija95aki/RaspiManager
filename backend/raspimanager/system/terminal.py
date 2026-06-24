"""A real shell over a PTY, bridged to a WebSocket.

Spawns an interactive login shell in a pseudo-terminal so the browser terminal
behaves exactly like a local bash session (job control, colors, prompts, sudo,
etc.). Output streams to the socket; keystrokes and resize events stream back.
"""
from __future__ import annotations

import asyncio
import fcntl
import os
import pty
import shutil
import signal
import struct
import termios
from typing import Optional

from ..config import settings
from .. import state as state_mod


def _login_shell() -> list[str]:
    # On-device, drop straight into the provisioned user's login shell so the
    # web CLI behaves exactly like the user's SSH session (home, env, sudo).
    st = state_mod.load()
    if not settings.dev_mode and st.provisioned and st.username:
        return ["su", "-", st.username]
    shell = os.environ.get("SHELL") or shutil.which("bash") or "/bin/sh"
    return [shell, "-l"]


class PtySession:
    """Owns one forked shell + its master fd."""

    def __init__(self) -> None:
        self.pid: Optional[int] = None
        self.fd: Optional[int] = None

    def spawn(self, cols: int = 80, rows: int = 24) -> None:
        pid, fd = pty.fork()
        if pid == 0:  # child
            env = os.environ.copy()
            env["TERM"] = "xterm-256color"
            env.setdefault("LANG", "C.UTF-8")
            try:
                os.execvpe(_login_shell()[0], _login_shell(), env)
            except Exception:
                os._exit(127)
        # parent
        self.pid = pid
        self.fd = fd
        self.resize(cols, rows)

    def resize(self, cols: int, rows: int) -> None:
        if self.fd is None:
            return
        winsize = struct.pack("HHHH", rows, cols, 0, 0)
        try:
            fcntl.ioctl(self.fd, termios.TIOCSWINSZ, winsize)
        except OSError:
            pass

    def write(self, data: bytes) -> None:
        if self.fd is not None:
            try:
                os.write(self.fd, data)
            except OSError:
                pass

    def close(self) -> None:
        if self.pid:
            try:
                os.kill(self.pid, signal.SIGHUP)
            except ProcessLookupError:
                pass
        if self.fd is not None:
            try:
                os.close(self.fd)
            except OSError:
                pass
        self.fd = None
        try:
            if self.pid:
                os.waitpid(self.pid, os.WNOHANG)
        except ChildProcessError:
            pass
        self.pid = None


async def bridge(websocket) -> None:
    """Run the read/write bridge until either side disconnects.

    Client → shell messages are JSON:
      {"type": "input", "data": "..."} | {"type": "resize", "cols": N, "rows": M}
    Shell → client messages are raw text frames of terminal output.
    """
    import json

    session = PtySession()
    session.spawn()
    loop = asyncio.get_running_loop()
    assert session.fd is not None

    output_queue: asyncio.Queue[Optional[bytes]] = asyncio.Queue()

    def _on_readable() -> None:
        try:
            data = os.read(session.fd, 65536)
        except OSError:
            data = b""
        if data:
            output_queue.put_nowait(data)
        else:  # EOF — shell exited
            output_queue.put_nowait(None)

    loop.add_reader(session.fd, _on_readable)

    async def pump_output() -> None:
        while True:
            chunk = await output_queue.get()
            if chunk is None:
                break
            await websocket.send_text(chunk.decode(errors="replace"))

    output_task = asyncio.create_task(pump_output())
    try:
        while True:
            raw = await websocket.receive_text()
            try:
                msg = json.loads(raw)
            except json.JSONDecodeError:
                continue
            kind = msg.get("type")
            if kind == "input":
                session.write(msg.get("data", "").encode())
            elif kind == "resize":
                session.resize(int(msg.get("cols", 80)), int(msg.get("rows", 24)))
    except Exception:
        pass
    finally:
        try:
            loop.remove_reader(session.fd)
        except (OSError, ValueError):
            pass
        output_task.cancel()
        session.close()
