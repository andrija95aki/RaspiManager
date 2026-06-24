#!/usr/bin/env bash
#
# Build the flashable RaspiManager .img using pi-gen in Docker.
#
#   ./build.sh
#
# Requirements: Docker (Desktop on macOS), node/npm, git, ~10 GB free disk.
# Output: pi-gen/deploy/*.zip  (a flashable image, written to ./image/deploy/)
#
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO="$(cd "${HERE}/.." && pwd)"
PIGEN_DIR="${HERE}/pi-gen"
STAGE_SRC="${HERE}/stage-raspimanager"
PAYLOAD="${STAGE_SRC}/01-raspimanager/files/raspimanager"

echo "==> 1/5 Building frontend"
( cd "${REPO}/frontend" && npm ci && npm run build )

echo "==> 2/5 Assembling payload"
rm -rf "${PAYLOAD}"
mkdir -p "${PAYLOAD}/backend" "${PAYLOAD}/frontend" "${PAYLOAD}/system"
# Backend without the local dev venv / caches.
rsync -a --exclude '.venv' --exclude '__pycache__' --exclude '.devstate' \
	"${REPO}/backend/" "${PAYLOAD}/backend/"
# Built frontend only (the app serves frontend/dist).
rsync -a "${REPO}/frontend/dist/" "${PAYLOAD}/frontend/dist/"
# System units / configs.
rsync -a "${REPO}/system/" "${PAYLOAD}/system/"

echo "==> 3/5 Fetching pi-gen"
if [ ! -d "${PIGEN_DIR}" ]; then
	git clone --depth 1 --branch bookworm https://github.com/RPi-Distro/pi-gen.git "${PIGEN_DIR}"
fi
# Link our stage + config into pi-gen.
rm -rf "${PIGEN_DIR}/stage-raspimanager"
cp -R "${STAGE_SRC}" "${PIGEN_DIR}/stage-raspimanager"
cp "${HERE}/config" "${PIGEN_DIR}/config"
# Ensure run scripts are executable (pi-gen only runs executable scripts).
find "${PIGEN_DIR}/stage-raspimanager" -name '*.sh' -exec chmod +x {} +
# Skip image export for the intermediate lite stages we reuse.
touch "${PIGEN_DIR}/stage0/SKIP_IMAGES" "${PIGEN_DIR}/stage1/SKIP_IMAGES" \
	"${PIGEN_DIR}/stage2/SKIP_IMAGES" 2>/dev/null || true

echo "==> 4/5 Building image with pi-gen (Docker) — this takes a while"
( cd "${PIGEN_DIR}" && ./build-docker.sh )

echo "==> 5/5 Collecting output"
mkdir -p "${HERE}/deploy"
cp -v "${PIGEN_DIR}/deploy/"* "${HERE}/deploy/" 2>/dev/null || true

echo
echo "Done. Flashable image(s) in: ${HERE}/deploy/"
echo "Flash with Raspberry Pi Imager or:  xz/unzip then dd / rpi-imager"
