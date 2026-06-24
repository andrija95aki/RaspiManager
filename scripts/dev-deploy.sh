#!/usr/bin/env bash
#
# Fast iteration: rsync the current backend + freshly built frontend onto a
# running Pi and restart the service — no full image rebuild.
#
#   ./scripts/dev-deploy.sh                                # uses 'raspi' SSH alias
#   ./scripts/dev-deploy.sh raspi-andrija.local
#   ./scripts/dev-deploy.sh andrija@192.168.1.42
#
# Assumes RaspiManager is already installed at /opt/raspimanager on the target
# (i.e. you flashed the image once). The SSH user needs passwordless sudo
# (the wizard-created user has it).
#
set -euo pipefail

# Default to the 'raspi' SSH alias (see ~/.ssh/config)
TARGET="${1:-raspi}"
[[ "${TARGET}" == *@* ]] || [[ "${TARGET}" == "raspi" ]] || TARGET="andrija@${TARGET}"

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"

echo "==> Building frontend"
( cd "${REPO}/frontend" && npm run build )

echo "==> Syncing backend → ${TARGET}:/opt/raspimanager/backend"
rsync -az --delete \
	--exclude '.venv' --exclude '__pycache__' --exclude '.devstate' \
	"${REPO}/backend/" "${TARGET}:/tmp/rm-backend/"

echo "==> Syncing frontend/dist"
rsync -az --delete "${REPO}/frontend/dist/" "${TARGET}:/tmp/rm-dist/"

echo "==> Installing on device + restarting service"
ssh "${TARGET}" 'sudo bash -s' <<'REMOTE'
set -e
sudo rsync -a /tmp/rm-backend/ /opt/raspimanager/backend/
sudo rsync -a --delete /tmp/rm-dist/ /opt/raspimanager/frontend/dist/
# Install any new/changed Python deps.
sudo /opt/raspimanager/venv/bin/pip install -q -r /opt/raspimanager/backend/requirements.txt
rm -rf /tmp/rm-backend /tmp/rm-dist
sudo systemctl restart raspimanager.service
sleep 1
systemctl is-active raspimanager.service && echo "raspimanager.service restarted OK"
REMOTE

echo "Done. Open http://${TARGET#*@}/"
