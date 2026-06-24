#!/usr/bin/env bash
#
# Push airplay-extras TV UI changes to a running Pi and rebuild.
#
#   ./scripts/deploy-tv.sh             # uses 'raspi' SSH alias
#   ./scripts/deploy-tv.sh raspi-andrija.local
#
set -euo pipefail

TARGET="${1:-raspi}"
REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
EXTRAS="${REPO}/airplay-extras"

[[ -d "${EXTRAS}" ]] || { echo "airplay-extras/ not found in repo" >&2; exit 1; }

echo "==> Syncing airplay-extras source → ${TARGET}"
rsync -az \
  --exclude '*.o' --exclude 'cec-volume' --exclude 'fb-menu' --exclude 'fb-idle-anim' \
  --rsync-path="sudo rsync" \
  "${EXTRAS}/" "${TARGET}:/usr/local/src/airplay-extras/"

echo "==> Building on device"
ssh "${TARGET}" 'sudo /usr/local/src/airplay-extras/build.sh 2>&1'

echo "==> Restarting airplay-idle (TV UI)"
ssh "${TARGET}" 'sudo systemctl restart airplay-idle.service && systemctl is-active airplay-idle.service'

echo "Done."
