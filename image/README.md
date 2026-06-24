# Building the RaspiManager image

This produces a flashable Raspberry Pi OS image with RaspiManager baked in.

## Prerequisites

- **Docker** (Docker Desktop on macOS) — pi-gen runs inside a container.
- **node + npm** — to build the frontend.
- **git**, and ~10 GB free disk.

## Build

```bash
cd image
./build.sh
```

What it does:

1. Builds the frontend (`frontend/dist`).
2. Assembles the payload (`backend/`, `frontend/dist`, `system/`) into the
   custom pi-gen stage.
3. Clones **pi-gen** (Bookworm branch) on first run.
4. Runs `pi-gen` in Docker against [`config`](config) + `stage-raspimanager`.
5. Copies the resulting `.zip` into `image/deploy/`.

## Flash

Use **Raspberry Pi Imager** (choose "Use custom" → the `.img`/`.zip` in
`image/deploy/`) or `dd`. Insert into the Pi 4 and power on.

## First boot flow

1. The Pi has no saved Wi-Fi → `raspimanager-ap.service` brings up an **open**
   access point `RaspiManager-XXXX` (captive portal on `10.0.0.1`).
2. Join that network from your laptop/phone. Your OS detects the captive portal
   and opens the **setup wizard** (or browse to any URL / `http://10.0.0.1`).
3. Pick Wi-Fi (or keep Ethernet), create your username + password.
4. RaspiManager creates the `raspi-<username>` sudo user, sets the hostname,
   joins your network, and drops the AP.
5. Reconnect your laptop to your normal network and open
   `http://raspi-<username>.local` → sign in → dashboard.

## Custom stage layout

```
stage-raspimanager/
├── prerun.sh                     copy rootfs from stage2
├── EXPORT_IMAGE                  export a .img after this stage
├── 00-packages                   apt deps (python, NetworkManager, dnsmasq-base, avahi…)
└── 01-raspimanager/
    ├── 00-run.sh                 (host) copy payload + units into rootfs
    ├── 01-run-chroot.sh          (chroot) venv + pip install + enable services
    └── files/raspimanager/       payload assembled by build.sh
```

## Bootstrap user

pi-gen requires a first user for headless boot; `config` seeds `raspi` /
`raspimanager`. RaspiManager runs as root and creates your real sudo user during
setup. Change or lock the bootstrap user afterwards if you want
(`sudo passwd -l raspi`).
