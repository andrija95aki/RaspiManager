#!/bin/sh
# Rebuild and reinstall the AirPlay-extras binaries + scripts + services.
# Run from this directory:  sudo ./build.sh
set -e
cd "$(dirname "$0")"

echo "compiling..."
cc -O2 -Wall -o cec-volume   cec-volume.c
cc -O2 -Wall -o fb-idle-anim fb-idle-anim.c -lm
cc -O2 -Wall -o fb-menu      fb-menu.c -lm      # needs font16x32.h alongside

echo "installing binaries + scripts -> /usr/local/bin ..."
install -m 0755 video-active airplay-volume airplay-idle-watch cec-volume fb-idle-anim fb-menu \
                fb-mount-usb fb-set-resolution fb-status /usr/local/bin/

echo "installing services -> /etc/systemd/system ..."
install -m 0644 cec-volume.service airplay-idle.service /etc/systemd/system/

systemctl daemon-reload
systemctl restart cec-volume.service airplay-idle.service
echo "done. services:"
systemctl is-active cec-volume.service airplay-idle.service
