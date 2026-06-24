# RaspiManager — Installation Guide

Turns a fresh **Raspberry Pi 4B** running Raspberry Pi OS Lite (64-bit, Bookworm)
into a fully-featured media appliance:

- Web management dashboard (captive setup portal, terminal, file manager, logs)
- AirPlay receiver (video via uxplay + audio via shairport-sync)
- Framebuffer TV UI with CEC remote control (home menu, video/music browser,
  visualizations, subtitle settings)
- File sharing (Samba — macOS Finder / iOS Files app)
- Torrent client (qBittorrent)
- USB HDD auto-mount

---

## What you need

- Raspberry Pi 4B
- microSD card (16 GB+) or USB SSD
- Official 5V/3A USB-C power supply
- Ethernet cable for the install (recommended over Wi-Fi)
- A computer with Node.js and Git

---

## Step 1 — Flash Raspberry Pi OS

1. Download **Raspberry Pi Imager** from <https://www.raspberrypi.com/software/>
2. Choose **Raspberry Pi OS Lite (64-bit)** — not Desktop
3. Click the **⚙ settings** gear icon before writing:
   - **Hostname** — e.g. `raspi-living`
   - **Username + password** — remember these
   - **SSH** → Enable → "Allow public-key authentication" → paste your public key
     ```bash
     cat ~/.ssh/id_ed25519.pub   # or id_rsa.pub
     ```
   - Optionally set Wi-Fi for the install (Ethernet is more reliable)
4. Write to card, insert into Pi, power on

---

## Step 2 — Verify SSH

```bash
ssh <username>@<hostname>.local
# e.g.  ssh andrija@raspi-living.local
```

If it connects, exit and continue on your computer.

---

## Step 3 — Get the repo

```bash
git clone https://github.com/andrija95aki/RaspiManager.git
cd RaspiManager
```

---

## Step 4 — Build the frontend

Requires Node.js 18+ on your computer (not the Pi).

```bash
cd frontend
npm install
npm run build
cd ..
```

> If Node.js isn't installed:
> - macOS: `brew install node`
> - Ubuntu/Debian: `sudo apt install nodejs npm`
> - Or install from <https://nodejs.org>

---

## Step 5 — Copy the repo to the Pi

```bash
rsync -a --progress \
  --exclude '.venv' --exclude 'node_modules' --exclude '.git' \
  --exclude 'image/pi-gen' --exclude '.DS_Store' \
  ./ <username>@<hostname>.local:~/RaspiManager/
```

---

## Step 6 — Run the install script

SSH into the Pi and run:

```bash
ssh <username>@<hostname>.local

cd ~/RaspiManager
sudo ./scripts/install.sh
```

This takes **5–15 minutes** (downloads packages, compiles the TV UI, sets up Python venv).

### Options

| Flag | Effect |
|------|--------|
| `--user NAME` | Specify the owner username (default: UID-1000 user) |
| `--overclock` | Apply 2 GHz overclock — **requires active cooling (fan)** |
| `--no-airplay` | Skip AirPlay receiver and TV UI |
| `--no-samba` | Skip Samba file sharing |
| `--no-torrent` | Skip qBittorrent |

Example with overclock:
```bash
sudo ./scripts/install.sh --overclock
```

---

## Step 7 — Reboot

```bash
sudo reboot
```

---

## Step 8 — First-time setup wizard

After reboot (allow ~30 seconds):

**With Ethernet:** open `http://<hostname>.local` in your browser.

**Without Ethernet:** the Pi broadcasts an open Wi-Fi network named
`RaspiManager-XXXX`. Join it — any URL you open redirects to the wizard at
`http://10.0.0.1`.

The wizard will:
1. Detect your network (Ethernet or let you pick Wi-Fi)
2. Ask you to create a dashboard username + password
3. Set the Pi hostname to `raspi-<username>`
4. Switch to your chosen network and bring up the dashboard

---

## Step 9 — Add SSH alias (optional, for easy updates)

On your computer, append to `~/.ssh/config`:

```
Host raspi-living
  HostName raspi-living.local
  User <username>
  IdentityFile ~/.ssh/id_ed25519
  ServerAliveInterval 10
  ServerAliveCountMax 6
  ConnectTimeout 20
  ConnectionAttempts 10
  TCPKeepAlive yes
```

Then `ssh raspi-living` just works.

---

## Post-install notes

### qBittorrent first login

On first run qBittorrent generates a temporary password. Find it with:
```bash
journalctl -u qbittorrent-nox | grep -i password
```
Then log in at `http://<hostname>.local:8080` and set a permanent password.

### USB HDD with ASMedia enclosure (174c:235c chip)

If your external drive keeps disconnecting, apply the UAS quirk:
```bash
sudo sed -i 's/$/ usb-storage.quirks=174c:235c:u/' /boot/firmware/cmdline.txt
sudo reboot
```

### Samba file sharing

Connect from macOS: **Finder → Go → Connect to Server → `smb://<hostname>.local`**

Connect from iOS: **Files app → Browse → ··· → Connect to Server → `smb://<hostname>.local`**

Shares: `media` (USB drives), `videos`, `home` — all read-only guest access.

### TV remote (HDMI-CEC)

The TV remote controls the on-screen menu when no video is playing:
- **Arrows / 1–6** — navigate the home grid
- **OK** — open / play
- **Back** — go up / return
- **Green** — next visualization (music) / subtitle settings menu (video)
- **Yellow** — previous visualization (music)
- **Red** — toggle shuffle (music)
- **Blue** — pause / resume
- **T (Subtitle)** — cycle subtitle tracks

---

## Deploying updates

After making changes, commit and push from your computer:

```bash
git add -A
git commit -m "describe your change"
git push
```

Then on any Pi that has the repo:

```bash
cd ~/RaspiManager && git pull

# Web app changes:
sudo ./scripts/dev-deploy.sh

# TV UI changes (recompiles fb-menu, cec-volume, etc.):
sudo ./scripts/deploy-tv.sh
```

Or use the SSH alias shortcuts from your computer:

```bash
# Push web app to the Pi directly:
./scripts/dev-deploy.sh raspi-living

# Push TV UI to the Pi directly:
./scripts/deploy-tv.sh raspi-living
```
