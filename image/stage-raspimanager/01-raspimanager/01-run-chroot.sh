#!/bin/bash -e
# In-chroot: build the Python venv, install the backend, enable services.

# Virtualenv + backend deps (piwheels provides arm64 wheels, incl. argon2-cffi).
python3 -m venv /opt/raspimanager/venv
/opt/raspimanager/venv/bin/pip install --no-cache-dir --upgrade pip
/opt/raspimanager/venv/bin/pip install --no-cache-dir \
	-r /opt/raspimanager/backend/requirements.txt \
	-r /opt/raspimanager/backend/requirements-device.txt

# Mutable state dir (owned by root, 0700 — holds password hash + secret key).
install -d -m 700 /var/lib/raspimanager

# Networking + remote access.
systemctl enable NetworkManager
systemctl enable ssh
systemctl enable avahi-daemon

# NM uses dnsmasq-base in shared mode; the standalone dnsmasq service would
# fight it for port 53, so make sure it is not enabled.
systemctl disable dnsmasq 2>/dev/null || true

# RaspiManager services.
systemctl enable raspimanager.service
systemctl enable raspimanager-ap.service
