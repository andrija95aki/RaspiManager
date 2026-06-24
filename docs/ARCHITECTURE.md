# RaspiManager Architecture

## Target platform

- **Raspberry Pi 4** (also works on Pi 5 / CM4).
- **Raspberry Pi OS Lite, 64-bit (Bookworm)**. Bookworm ships **NetworkManager**
  as the default network stack, which gives us clean programmatic control of both
  the access-point and the client Wi-Fi connection via `nmcli`.

## Lifecycle / state machine

The whole system is driven by a single state file:
`/var/lib/raspimanager/state.json`.

```
                 ┌─────────────┐
   first boot    │  UNPROVISIONED   │   AP up + captive portal + setup wizard
 ───────────────▶│  (provisioned=false)│
                 └──────┬──────┘
                        │  user finishes wizard
                        ▼
                 ┌─────────────┐
                 │   PROVISIONED   │   AP down, joined LAN/Wi-Fi, dashboard + auth
                 │ (provisioned=true) │
                 └─────────────┘
```

- **UNPROVISIONED**: `raspimanager-ap.service` brings up the host AP + dnsmasq
  captive portal. The web app serves the **setup wizard** and ignores auth.
- After the wizard completes provisioning, the app tears down the AP, brings up
  the chosen network, flips `provisioned=true`, and restarts into dashboard mode.
- **PROVISIONED**: app serves the **dashboard**, gated by login.

## Components

### Backend — FastAPI (`backend/raspimanager`)

| Module | Responsibility |
|--------|----------------|
| `main.py` | App factory, router mounts, static frontend, lifespan |
| `config.py` | Settings (paths, ports, AP SSID) from env |
| `platform.py` | Detect real Pi vs dev mode; gate privileged actions |
| `state.py` | Read/write the JSON state file |
| `auth.py` | Password hashing + signed session cookies |
| `system/stats.py` | CPU / memory / temperature / processes (psutil) |
| `system/terminal.py` | PTY-backed shell bridged to a WebSocket |
| `system/network.py` | `nmcli` wrappers: scan, connect, AP up/down, LAN detect |
| `system/provisioning.py` | Create sudo user, set `raspi-<user>` hostname |
| `routers/*` | HTTP/WS endpoints per area |

A **platform abstraction** lets the same code run on the Mac for UI development
(`RASPIMANAGER_DEV=1`): privileged operations are logged + faked, while psutil and
the PTY terminal use the host directly.

### Frontend — Vite SPA (`frontend`)

Single bundle (everything inlined locally — a captive portal has **no internet**,
so no CDNs). Two top-level views chosen from `/api/state`:

- **SetupWizard**: LAN check → Wi-Fi pick → account → provisioning progress.
- **Dashboard**: Terminal (xterm.js), SSH/VS Code cards, live System Monitor.

### System integration (`system/`)

- `raspimanager.service` — runs the FastAPI app (uvicorn) on `:80`.
- `raspimanager-ap.service` — only active while unprovisioned; brings up the AP
  and the captive dnsmasq instance.
- NetworkManager AP profile + `dnsmasq` config that answers **every** DNS query
  with the Pi's portal IP and serves the OS captive-portal probe URLs so phones
  and laptops auto-pop the login sheet.

### Captive portal mechanics

1. AP assigns clients an IP via dnsmasq DHCP (e.g. `10.0.0.0/24`, Pi = `10.0.0.1`).
2. dnsmasq `address=/#/10.0.0.1` resolves all hostnames to the Pi.
3. The web server answers OS probe endpoints (`/generate_204`,
   `/hotspot-detect.html`, `/ncsi.txt`, …) with a redirect to the wizard, which
   triggers the "Sign in to network" prompt on the client device.

### Image build (`image/`)

`pi-gen` with a custom stage that installs Python deps, NetworkManager, dnsmasq,
the RaspiManager app, and enables the systemd services + SSH. Produces a flashable
`.img`. On macOS the build runs in Docker.

## Security notes

- Dashboard auth: password hashed with `bcrypt`/`argon2`; session via a signed,
  HttpOnly cookie. Terminal + stats WebSockets require a valid session.
- The created Linux user gets `sudo`; the same credentials log into the dashboard.
- SSH is enabled for Remote-SSH / VS Code; the dashboard surfaces the host, user,
  and IP.
