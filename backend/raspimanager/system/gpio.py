"""GPIO control for the Pi 40-pin header.

On-device uses `lgpio` (modern, works on Pi 4/5 under Bookworm, headless). In
dev mode an in-memory virtual GPIO mirrors the same API so the UI is testable.

Pin model: BCM number is the identity; we also report the physical header pin
and the default special function for display.
"""
from __future__ import annotations

import logging
import threading
from typing import Optional

from ..config import settings

log = logging.getLogger("raspimanager.gpio")

# bcm, physical pin, default-function label
_HEADER = [
    (2, 3, "I2C1 SDA"), (3, 5, "I2C1 SCL"), (4, 7, "GPCLK0"),
    (14, 8, "UART TXD"), (15, 10, "UART RXD"), (17, 11, ""),
    (18, 12, "PCM CLK / PWM0"), (27, 13, ""), (22, 15, ""), (23, 16, ""),
    (24, 18, ""), (10, 19, "SPI0 MOSI"), (9, 21, "SPI0 MISO"), (25, 22, ""),
    (11, 23, "SPI0 SCLK"), (8, 24, "SPI0 CE0"), (7, 26, "SPI0 CE1"),
    (5, 29, ""), (6, 31, ""), (12, 32, "PWM0"), (13, 33, "PWM1"),
    (19, 35, "PCM FS / PWM1"), (16, 36, ""), (26, 37, ""),
    (20, 38, "PCM DIN"), (21, 40, "PCM DOUT"),
]
VALID_BCM = {b for b, _, _ in _HEADER}
PULLS = {"off", "up", "down"}
MODES = {"input", "output"}


class _MockController:
    """Virtual GPIO for dev mode — remembers mode/value/pull per pin."""

    def __init__(self) -> None:
        self._pins: dict[int, dict] = {
            b: {"mode": "input", "value": 0, "pull": "off"} for b in VALID_BCM
        }
        self._lock = threading.Lock()

    @property
    def available(self) -> bool:
        return True  # virtual

    @property
    def backend(self) -> str:
        return "mock"

    def configure(self, bcm: int, mode: str, pull: str = "off") -> None:
        with self._lock:
            p = self._pins[bcm]
            p["mode"] = mode
            p["pull"] = pull if mode == "input" else "off"
            if mode == "input":
                p["value"] = 1 if pull == "up" else 0

    def write(self, bcm: int, value: int) -> None:
        with self._lock:
            self._pins[bcm]["mode"] = "output"
            self._pins[bcm]["value"] = 1 if value else 0

    def read(self, bcm: int) -> int:
        return self._pins[bcm]["value"]

    def state(self, bcm: int) -> dict:
        return dict(self._pins[bcm])


class _LgpioController:
    """Real GPIO via lgpio. Tracks per-line claim so reads/writes are valid."""

    def __init__(self) -> None:
        import lgpio  # noqa: F401  (import error → caller falls back to mock)
        self._lgpio = lgpio
        self._handle = self._open_chip()
        self._claims: dict[int, dict] = {}
        self._lock = threading.Lock()

    def _open_chip(self) -> int:
        # Pi 4 → gpiochip0; Pi 5 → gpiochip4. Try the common ones.
        last_err: Optional[Exception] = None
        for chip in (0, 4):
            try:
                return self._lgpio.gpiochip_open(chip)
            except Exception as exc:  # noqa: BLE001
                last_err = exc
        raise RuntimeError(f"no usable gpiochip: {last_err}")

    @property
    def available(self) -> bool:
        return True

    @property
    def backend(self) -> str:
        return "lgpio"

    def _free(self, bcm: int) -> None:
        if bcm in self._claims:
            try:
                self._lgpio.gpio_free(self._handle, bcm)
            except Exception:  # noqa: BLE001
                pass
            self._claims.pop(bcm, None)

    def configure(self, bcm: int, mode: str, pull: str = "off") -> None:
        lg = self._lgpio
        with self._lock:
            self._free(bcm)
            if mode == "output":
                lg.gpio_claim_output(self._handle, bcm, 0)
                self._claims[bcm] = {"mode": "output", "pull": "off"}
            else:
                flags = 0
                if pull == "up":
                    flags = lg.SET_BIAS_PULL_UP
                elif pull == "down":
                    flags = lg.SET_BIAS_PULL_DOWN
                lg.gpio_claim_input(self._handle, bcm, flags)
                self._claims[bcm] = {"mode": "input", "pull": pull}

    def write(self, bcm: int, value: int) -> None:
        with self._lock:
            if self._claims.get(bcm, {}).get("mode") != "output":
                self.configure(bcm, "output")
            self._lgpio.gpio_write(self._handle, bcm, 1 if value else 0)

    def read(self, bcm: int) -> int:
        with self._lock:
            if bcm not in self._claims:
                self._lgpio.gpio_claim_input(self._handle, bcm, 0)
                self._claims[bcm] = {"mode": "input", "pull": "off"}
            return int(self._lgpio.gpio_read(self._handle, bcm))

    def state(self, bcm: int) -> dict:
        claim = self._claims.get(bcm)
        if not claim:
            return {"mode": "input", "value": self.read(bcm), "pull": "off"}
        return {"mode": claim["mode"], "value": self.read(bcm), "pull": claim.get("pull", "off")}


def _build_controller():
    if not settings.dev_mode:
        try:
            return _LgpioController()
        except Exception as exc:  # noqa: BLE001
            log.warning("lgpio unavailable (%s); using mock GPIO", exc)
    return _MockController()


_controller = None


def controller():
    global _controller
    if _controller is None:
        _controller = _build_controller()
    return _controller


# --- public API -----------------------------------------------------------

def list_pins() -> dict:
    c = controller()
    pins = []
    for bcm, phys, func in _HEADER:
        st = c.state(bcm)
        pins.append({
            "bcm": bcm,
            "physical": phys,
            "name": f"GPIO{bcm}",
            "function": func,
            "mode": st["mode"],
            "value": st["value"],
            "pull": st["pull"],
        })
    return {"backend": c.backend, "pins": pins}


def configure(bcm: int, mode: str, pull: str = "off") -> tuple[bool, str]:
    if bcm not in VALID_BCM:
        return False, f"GPIO{bcm} is not a controllable header pin"
    if mode not in MODES:
        return False, "mode must be 'input' or 'output'"
    if pull not in PULLS:
        return False, "pull must be 'off', 'up' or 'down'"
    controller().configure(bcm, mode, pull)
    return True, f"GPIO{bcm} set to {mode}"


def write(bcm: int, value: int) -> tuple[bool, str]:
    if bcm not in VALID_BCM:
        return False, f"GPIO{bcm} is not a controllable header pin"
    controller().write(bcm, 1 if value else 0)
    return True, f"GPIO{bcm} = {1 if value else 0}"
