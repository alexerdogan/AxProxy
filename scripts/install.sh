#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${ROOT_DIR}/build"
BIN_DIR="${HOME}/.local/bin"
SYSTEMD_USER_DIR="${HOME}/.config/systemd/user"

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_DIR}" -j

mkdir -p "${BIN_DIR}"
cp "${BUILD_DIR}/axproxy" "${BIN_DIR}/axproxy"
chmod +x "${BIN_DIR}/axproxy"

mkdir -p "${SYSTEMD_USER_DIR}"
cp "${ROOT_DIR}/systemd/axproxy.service" "${SYSTEMD_USER_DIR}/axproxy.service"

systemctl --user daemon-reload
systemctl --user enable axproxy.service

echo "Installed axproxy to ${BIN_DIR}/axproxy"
echo "Start service: systemctl --user start axproxy"
echo "Status: systemctl --user status axproxy"
