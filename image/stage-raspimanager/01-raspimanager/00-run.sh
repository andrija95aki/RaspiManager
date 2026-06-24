#!/bin/bash -e
# Host-side: copy the assembled RaspiManager payload into the image rootfs and
# place systemd units + the captive dnsmasq snippet.
#
# build.sh populates ./files/raspimanager/ with: backend/, frontend/dist, system/

install -d "${ROOTFS_DIR}/opt/raspimanager"
rsync -a files/raspimanager/ "${ROOTFS_DIR}/opt/raspimanager/"

# systemd units
install -m 644 files/raspimanager/system/systemd/raspimanager.service \
	"${ROOTFS_DIR}/etc/systemd/system/raspimanager.service"
install -m 644 files/raspimanager/system/systemd/raspimanager-ap.service \
	"${ROOTFS_DIR}/etc/systemd/system/raspimanager-ap.service"

# Captive DNS-hijack snippet for NetworkManager shared (AP) mode.
install -d "${ROOTFS_DIR}/etc/NetworkManager/dnsmasq-shared.d"
install -m 644 \
	files/raspimanager/system/networkmanager/dnsmasq-shared.d/010-raspimanager-captive.conf \
	"${ROOTFS_DIR}/etc/NetworkManager/dnsmasq-shared.d/010-raspimanager-captive.conf"
