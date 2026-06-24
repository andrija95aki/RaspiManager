# RaspiManager

A custom Raspberry Pi 4 image that turns a freshly-flashed Pi into a fully
web-managed device. On first boot it broadcasts its own Wi-Fi network and runs a
**captive portal**: connect from your laptop, open any URL, and you are redirected
to the RaspiManager setup wizard.

## What it does

1. **First boot** → Pi creates a host Wi-Fi AP (`RaspiManager-XXXX`) and a captive
   portal. Any web request is redirected to the setup wizard.
2. **Setup wizard**
   - Detects internet over the LAN cable; if none, lets you pick a Wi-Fi network
     for the Pi to join.
   - Asks you to create a dashboard username + password.
   - Sets the hostname to `raspi-<username>` and creates a Linux user with that
     name + password and `sudo` privileges.
3. **Dashboard** (after setup)
   - **Web CLI** — a real bash terminal in the browser (PTY over WebSocket).
   - **SSH details** — copy-paste connection info for `ssh`.
   - **System monitor** — live CPU, memory, temperature, and process info.
   - **VS Code** — Remote-SSH connection details so you can keep developing
     on the device.

## Repository layout

```
backend/      FastAPI app: setup wizard, dashboard, terminal, stats, network
frontend/     Vite SPA: captive setup wizard + management dashboard
system/       systemd units, NetworkManager AP profile, dnsmasq captive config,
              first-boot scripts
image/        pi-gen custom stage + Docker build to produce a flashable .img
scripts/      dev helpers (rsync deploy to a running Pi)
docs/         architecture notes
```

## Quick start (development on your laptop)

```bash
cd backend
python3 -m venv .venv && source .venv/bin/activate
pip install -r requirements.txt
RASPIMANAGER_DEV=1 uvicorn raspimanager.main:app --reload --port 8080
```

`RASPIMANAGER_DEV=1` runs in **dev mode**: network/provisioning side effects are
mocked, but stats and the web terminal use your real machine, so you can build and
preview the UI without a Pi.

## Install on stock Raspberry Pi OS (no image build needed)

The custom `.img` (below) must be built on Linux — pi-gen cannot build on
Apple-Silicon macOS (the Docker VM kernel lacks the 32-bit personality
debootstrap needs). To get running on a Mac, install onto stock Pi OS instead:

1. Flash **Raspberry Pi OS Lite (64-bit)** with Raspberry Pi Imager. In the
   settings: enable SSH (set a user/password) and give it internet for the
   install (Ethernet recommended).
2. Build the frontend on your computer: `cd frontend && npm run build`.
3. Copy the repo to the Pi and run the installer:
   ```bash
   rsync -a --exclude .venv --exclude node_modules --exclude .git \
       --exclude image/pi-gen ./ pi@raspberrypi.local:~/RaspiManager/
   ssh pi@raspberrypi.local 'cd ~/RaspiManager && sudo ./scripts/install.sh'
   ssh pi@raspberrypi.local 'sudo reboot'
   ```
4. After reboot the Pi broadcasts the `RaspiManager-XXXX` captive AP — join it
   and complete the wizard.

## Build the flashable image (Linux only)

See [`image/README.md`](image/README.md). Requires an x86_64 Linux host (or CI);
**does not work on macOS**. Builds run in Docker:

```bash
cd image && ./build.sh
```

## Architecture

See [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md).
