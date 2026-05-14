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

BACKEND_TARGET_DIR="${HOME}/.local/lib/axproxy"
BACKEND_TARGET="${BACKEND_TARGET_DIR}/cli-proxy-api-plus"
mkdir -p "${BACKEND_TARGET_DIR}"

if [ ! -x "${BACKEND_TARGET}" ]; then
  "${ROOT_DIR}/scripts/provision-backend.sh" || true
fi

if [ -x "${BACKEND_TARGET}" ]; then
  "${BIN_DIR}/axproxy" config set backend.executable "${BACKEND_TARGET}" || true
  "${BIN_DIR}/axproxy" config set config.base "${ROOT_DIR}/../CLIProxyAPIPlus/config.example.yaml" || true
  "${BIN_DIR}/axproxy" config set proxy.port "8317" || true
  "${BIN_DIR}/axproxy" config set backend.port "8318" || true
  "${BIN_DIR}/axproxy" config set backend.args "" || true
  "${BIN_DIR}/axproxy" config set backend.health.path "/healthz" || true
  "${BIN_DIR}/axproxy" config set backend.health.require_version "true" || true
  "${BIN_DIR}/axproxy" config set backend.health.version_header "x-cpa-version" || true
else
  echo "Warning: backend binary not found at ${BACKEND_TARGET}; configure backend.executable manually."
fi

mkdir -p "${SYSTEMD_USER_DIR}"
cp "${ROOT_DIR}/systemd/axproxy.service" "${SYSTEMD_USER_DIR}/axproxy.service"

systemctl --user daemon-reload
systemctl --user enable axproxy.service

echo "Installed axproxy to ${BIN_DIR}/axproxy"
echo "Start service: systemctl --user start axproxy"
echo "Status: systemctl --user status axproxy"
