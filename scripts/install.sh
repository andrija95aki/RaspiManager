#!/usr/bin/env bash
#
# RaspiManager full install script
#
# Turns a fresh Raspberry Pi OS Lite (Bookworm 64-bit) into a fully-featured
# media appliance:
#   • Web management dashboard  (captive setup portal, terminal, GPIO, logs, etc.)
#   • AirPlay receiver          (uxplay video + shairport-sync audio)
#   • TV framebuffer UI         (home menu, video/music browser, CEC remote control)
#   • File manager + torrents   (web UI + qBittorrent)
#   • Network file sharing      (Samba — macOS / iOS SMB)
#   • USB auto-mount            (udev + fb-mount-usb)
#   • System hardening          (persistent journal, fake-hwclock)
#
# Usage (run ON THE PI as root, from the repo directory):
#
#   sudo ./scripts/install.sh [OPTIONS]
#
# Options:
#   --user  NAME     Primary user to configure for (default: first UID-1000 user)
#   --no-airplay     Skip AirPlay / TV UI components
#   --no-samba       Skip Samba file sharing
#   --no-torrent     Skip qBittorrent
#   --overclock      Apply 2 GHz overclock (needs active cooling — fan required)
#   --help           Show this help
#
# Before running:
#   1. Build the frontend on your computer:   cd frontend && npm run build
#   2. Copy the whole repo to the Pi (rsync or scp)
#   3. Run this script as root on the Pi
#
set -euo pipefail

# ── argument parsing ──────────────────────────────────────────────────────────
OPT_OWNER=""
OPT_NO_AIRPLAY=0
OPT_NO_SAMBA=0
OPT_NO_TORRENT=0
OPT_OVERCLOCK=0

while [[ $# -gt 0 ]]; do
  case "$1" in
    --user)      OPT_OWNER="$2"; shift 2 ;;
    --no-airplay) OPT_NO_AIRPLAY=1; shift ;;
    --no-samba)  OPT_NO_SAMBA=1; shift ;;
    --no-torrent) OPT_NO_TORRENT=1; shift ;;
    --overclock) OPT_OVERCLOCK=1; shift ;;
    --help)
      grep '^#' "$0" | grep -v '#!/' | sed 's/^# \?//'
      exit 0 ;;
    *) echo "Unknown option: $1" >&2; exit 1 ;;
  esac
done

# ── preconditions ─────────────────────────────────────────────────────────────
[[ "$(id -u)" -eq 0 ]] || { echo "Please run as root:  sudo $0" >&2; exit 1; }

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

if [[ ! -f "${REPO}/frontend/dist/index.html" ]]; then
  echo "ERROR: frontend/dist not found." >&2
  echo "Build it first on your computer:  cd frontend && npm install && npm run build" >&2
  exit 1
fi

# Detect primary user (UID 1000 by default)
if [[ -n "${OPT_OWNER}" ]]; then
  OWNER="${OPT_OWNER}"
else
  OWNER="$(getent passwd 1000 | cut -d: -f1 || true)"
  [[ -n "${OWNER}" ]] || { echo "No UID-1000 user found. Specify one with --user NAME" >&2; exit 1; }
fi
OWNER_HOME="$(getent passwd "${OWNER}" | cut -d: -f6)"
echo "==> Owner user: ${OWNER}  (home: ${OWNER_HOME})"

if ! grep -qi "raspberry pi" /proc/device-tree/model 2>/dev/null; then
  echo "WARNING: this does not look like a Raspberry Pi. Continuing in 3 s..."
  sleep 3
fi

DEST="/opt/raspimanager"
STATE_DIR="/var/lib/raspimanager"
EXTRAS_SRC="${REPO}/airplay-extras"
EXTRAS_DEST="/usr/local/src/airplay-extras"
export DEBIAN_FRONTEND=noninteractive

# ── helper ────────────────────────────────────────────────────────────────────
step() { echo; echo "════════════════════════════════════"; echo "  $*"; echo "════════════════════════════════════"; }

# ── 1. system packages ────────────────────────────────────────────────────────
step "1 / 9  Installing system packages"
apt-get update -y -q

PKGS=(
  # Python + build tools
  python3 python3-venv python3-dev build-essential libffi-dev swig liblgpio-dev
  # Networking
  network-manager dnsmasq-base avahi-daemon
  # System tools
  fake-hwclock rsync fbset v4l-utils kms++-utils udisks2
  # Filesystem support
  ntfs-3g exfatprogs dosfstools
  # Media / mpv
  mpv ffmpeg gstreamer1.0-alsa gstreamer1.0-libav
  gstreamer1.0-plugins-bad gstreamer1.0-plugins-base gstreamer1.0-plugins-good
  gstreamer1.0-tools
  # Subtitle search (subliminal installed later in venv)
  # qrencode for dashboard QR codes
  qrencode
)

if [[ ${OPT_NO_AIRPLAY} -eq 0 ]]; then
  PKGS+=(uxplay shairport-sync)
fi
if [[ ${OPT_NO_SAMBA} -eq 0 ]]; then
  PKGS+=(samba)
fi
if [[ ${OPT_NO_TORRENT} -eq 0 ]]; then
  PKGS+=(qbittorrent-nox)
fi

apt-get install -y --no-install-recommends "${PKGS[@]}"

# ── 2. web app ────────────────────────────────────────────────────────────────
step "2 / 9  Installing RaspiManager web app"
install -d "${DEST}"
rsync -a --delete \
  --exclude '.venv' --exclude '__pycache__' --exclude '.devstate' \
  "${REPO}/backend/" "${DEST}/backend/"
install -d "${DEST}/frontend"
rsync -a --delete "${REPO}/frontend/dist/" "${DEST}/frontend/dist/"
rsync -a --delete "${REPO}/system/" "${DEST}/system/"

# ── 3. Python venv ────────────────────────────────────────────────────────────
step "3 / 9  Creating Python virtualenv"
python3 -m venv "${DEST}/venv"
"${DEST}/venv/bin/pip" install --no-cache-dir --upgrade pip
"${DEST}/venv/bin/pip" install --no-cache-dir \
  -r "${DEST}/backend/requirements.txt" \
  -r "${DEST}/backend/requirements-device.txt"
# Subtitle finder
"${DEST}/venv/bin/pip" install --no-cache-dir subliminal || \
  echo "  WARNING: subliminal install failed — subtitle search won't work"

# ── 4. airplay extras (TV UI, CEC, fb-menu) ──────────────────────────────────
if [[ ${OPT_NO_AIRPLAY} -eq 0 ]]; then
  step "4 / 9  Building AirPlay TV UI (fb-menu, cec-volume, fb-idle-anim)"

  [[ -d "${EXTRAS_SRC}" ]] || \
    { echo "ERROR: airplay-extras/ not found in repo" >&2; exit 1; }

  # Copy source to device-standard location
  install -d "${EXTRAS_DEST}"
  rsync -a --exclude '*.o' --exclude 'cec-volume' --exclude 'fb-menu' \
    --exclude 'fb-idle-anim' \
    "${EXTRAS_SRC}/" "${EXTRAS_DEST}/"

  # Substitute owner home path in C source (fb-menu.c has hardcoded /home/andrija)
  sed -i "s|/home/andrija|${OWNER_HOME}|g" "${EXTRAS_DEST}/fb-menu.c"

  # Build all binaries and install
  bash "${EXTRAS_DEST}/build.sh"

  # AirPlay service (uxplay)
  install -d /var/lib/uxplay
  install -m 644 "${REPO}/system/systemd/airplay.service" \
    /etc/systemd/system/airplay.service
  # Substitute home path in airplay-related scripts
  sed -i "s|/home/andrija|${OWNER_HOME}|g" /usr/local/bin/airplay-volume 2>/dev/null || true
  sed -i "s|/home/andrija|${OWNER_HOME}|g" /usr/local/bin/fb-status 2>/dev/null || true
else
  step "4 / 9  Skipping AirPlay TV UI (--no-airplay)"
fi

# ── 5. USB auto-mount ─────────────────────────────────────────────────────────
step "5 / 9  Setting up USB auto-mount"
install -m 755 "${REPO}/system/udev/fb-mount-usb"  /usr/local/bin/fb-mount-usb
install -m 755 "${REPO}/system/udev/fb-umount-usb" /usr/local/bin/fb-umount-usb
install -m 644 "${REPO}/system/udev/99-fb-mount-usb.rules" \
  /etc/udev/rules.d/99-fb-mount-usb.rules
install -m 644 "${REPO}/system/systemd/fb-mount-usb.service" \
  /etc/systemd/system/fb-mount-usb.service
udevadm control --reload-rules

# ── 6. samba file sharing ─────────────────────────────────────────────────────
if [[ ${OPT_NO_SAMBA} -eq 0 ]]; then
  step "6 / 9  Configuring Samba (SMB shares for macOS / iOS)"
  # Back up original smb.conf if present and not already backed up
  [[ -f /etc/samba/smb.conf ]] && \
    [[ ! -f /etc/samba/smb.conf.orig ]] && \
    cp /etc/samba/smb.conf /etc/samba/smb.conf.orig
  sed "s|__OWNER_HOME__|${OWNER_HOME}|g" \
    "${REPO}/system/samba/smb.conf" > /etc/samba/smb.conf
else
  step "6 / 9  Skipping Samba (--no-samba)"
fi

# ── 7. qBittorrent ───────────────────────────────────────────────────────────
if [[ ${OPT_NO_TORRENT} -eq 0 ]]; then
  step "7 / 9  Setting up qBittorrent"
  # Create qbittorrent user if not exists
  id qbittorrent &>/dev/null || \
    useradd -r -m -d /var/lib/qbittorrent qbittorrent
  # Install service if it came with the repo (generated by raspimanager previously)
  if [[ -f /etc/systemd/system/qbittorrent-nox.service ]]; then
    : # already installed
  else
    cat > /etc/systemd/system/qbittorrent-nox.service << 'QBSVC'
[Unit]
Description=qBittorrent-nox (headless BitTorrent client)
After=network-online.target
Wants=network-online.target

[Service]
Type=exec
User=qbittorrent
ExecStart=/usr/bin/qbittorrent-nox --webui-port=8080 --no-splash
Restart=on-failure
RestartSec=5

[Install]
WantedBy=multi-user.target
QBSVC
  fi
else
  step "7 / 9  Skipping qBittorrent (--no-torrent)"
fi

# ── 8. system configuration ──────────────────────────────────────────────────
step "8 / 9  Applying system configuration"

# Persistent journald (override Pi OS vendor volatile-storage drop-in)
install -d /etc/systemd/journald.conf.d
install -m 644 "${REPO}/system/journald/99-persistent.conf" \
  /etc/systemd/journald.conf.d/99-persistent.conf

# fake-hwclock — save initial timestamp
fake-hwclock save 2>/dev/null || true
systemctl enable fake-hwclock 2>/dev/null || true

# Install and configure NetworkManager captive portal
install -d /etc/NetworkManager/dnsmasq-shared.d
install -m 644 \
  "${DEST}/system/networkmanager/dnsmasq-shared.d/010-raspimanager-captive.conf" \
  /etc/NetworkManager/dnsmasq-shared.d/010-raspimanager-captive.conf

install -d -m 700 "${STATE_DIR}"

# Optional overclock (Pi 4, requires active cooling)
if [[ ${OPT_OVERCLOCK} -eq 1 ]]; then
  CFG=/boot/firmware/config.txt
  if ! grep -q "arm_freq=2000" "${CFG}"; then
    cat >> "${CFG}" << 'OCLOCK'

# RaspiManager overclock — Pi 4 with fan cooling (2 GHz, +11% over stock)
over_voltage=6
arm_freq=2000
gpu_freq=700
OCLOCK
    echo "  Overclock added to ${CFG} (takes effect after reboot)"
  else
    echo "  Overclock already present in ${CFG}"
  fi
fi

# ── 9. enable and start services ─────────────────────────────────────────────
step "9 / 9  Enabling services"
systemctl daemon-reload
systemctl enable NetworkManager ssh avahi-daemon fake-hwclock
systemctl disable dnsmasq 2>/dev/null || true

# RaspiManager web app
install -m 644 "${DEST}/system/systemd/raspimanager.service" \
  /etc/systemd/system/raspimanager.service
install -m 644 "${DEST}/system/systemd/raspimanager-ap.service" \
  /etc/systemd/system/raspimanager-ap.service
systemctl enable raspimanager.service raspimanager-ap.service

# USB auto-mount
systemctl enable fb-mount-usb.service

if [[ ${OPT_NO_AIRPLAY} -eq 0 ]]; then
  systemctl enable airplay.service
  systemctl enable airplay-idle.service
  systemctl enable cec-volume.service
  mkdir -p /var/lib/uxplay
fi

if [[ ${OPT_NO_SAMBA} -eq 0 ]]; then
  systemctl enable smbd nmbd
fi

if [[ ${OPT_NO_TORRENT} -eq 0 ]]; then
  systemctl enable qbittorrent-nox.service
fi

# Restart journald to pick up persistent config
systemctl restart systemd-journald || true

# Start web app now (safe; AP service comes up on reboot)
systemctl restart raspimanager.service
sleep 2
systemctl is-active --quiet raspimanager.service \
  && echo "  raspimanager.service running ✓" \
  || { echo "  raspimanager.service FAILED:"; journalctl -u raspimanager.service -n 20 --no-pager; exit 1; }

# ── done ─────────────────────────────────────────────────────────────────────
cat << DONE

════════════════════════════════════════════════════════════════
  RaspiManager installed successfully.

  ► Reboot to activate everything:  sudo reboot

  After reboot:
    • Pi broadcasts  RaspiManager-XXXX  Wi-Fi (if no Wi-Fi configured)
    • Join it → browser opens setup wizard at http://10.0.0.1
    • Or connect over Ethernet and go to  http://raspberrypi.local
    • Complete setup → dashboard available at http://raspi-<username>.local

  TV remote:  CEC buttons control the home menu, video/music browser,
              AirPlay status, and subtitle settings.
  File sharing (macOS/iOS):  smb://${HOSTNAME}.local
DONE

if [[ ${OPT_OVERCLOCK} -eq 0 ]]; then
  echo "  TIP: run with --overclock for 2 GHz (requires a fan)"
fi
echo
