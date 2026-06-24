"""Runtime configuration, sourced from environment variables.

Everything has a sensible default so the app runs unconfigured in dev mode.
On the device these are set by the systemd unit / image build.
"""
from __future__ import annotations

import os
import secrets
from dataclasses import dataclass, field
from pathlib import Path


def _env_path(name: str, default: str) -> Path:
    return Path(os.environ.get(name, default))


def _is_dev() -> bool:
    # Explicit override always wins; otherwise we infer from the hardware.
    if "RASPIMANAGER_DEV" in os.environ:
        return os.environ["RASPIMANAGER_DEV"] not in ("0", "", "false", "False")
    model = Path("/proc/device-tree/model")
    try:
        return "raspberry pi" not in model.read_text(errors="ignore").lower()
    except OSError:
        return True  # not a Pi → dev mode


def _env_flag(name: str, default: bool) -> bool:
    raw = os.environ.get(name)
    if raw is None:
        return default
    return raw not in ("0", "", "false", "False")


@dataclass(frozen=True)
class Settings:
    dev_mode: bool = field(default_factory=_is_dev)

    # Where mutable runtime state lives.
    state_dir: Path = field(
        default_factory=lambda: _env_path(
            "RASPIMANAGER_STATE_DIR",
            "./.devstate" if _is_dev() else "/var/lib/raspimanager",
        )
    )

    # Captive-portal / access-point parameters.
    ap_ssid_prefix: str = os.environ.get("RASPIMANAGER_AP_SSID", "RaspiManager")
    ap_address: str = os.environ.get("RASPIMANAGER_AP_ADDR", "10.0.0.1")
    ap_iface: str = os.environ.get("RASPIMANAGER_AP_IFACE", "wlan0")

    # Connectivity watchdog: on a provisioned device, fall back to the captive
    # AP if all connectivity is lost for longer than the grace period. Disabled
    # in dev by default (no real radio to manage); override with RASPIMANAGER_WATCHDOG.
    watchdog_enabled: bool = field(
        default_factory=lambda: _env_flag("RASPIMANAGER_WATCHDOG", not _is_dev())
    )
    watchdog_grace_seconds: float = float(
        os.environ.get("RASPIMANAGER_WATCHDOG_GRACE", "60")
    )
    watchdog_poll_seconds: float = float(
        os.environ.get("RASPIMANAGER_WATCHDOG_POLL", "15")
    )

    # Secret used to sign session cookies. Persisted to state_dir so sessions
    # survive restarts; regenerated if missing.
    @property
    def secret_key(self) -> str:
        key_file = self.state_dir / "secret.key"
        try:
            return key_file.read_text().strip()
        except OSError:
            self.state_dir.mkdir(parents=True, exist_ok=True)
            key = secrets.token_hex(32)
            key_file.write_text(key)
            try:
                key_file.chmod(0o600)
            except OSError:
                pass
            return key

    @property
    def state_file(self) -> Path:
        return self.state_dir / "state.json"


settings = Settings()
