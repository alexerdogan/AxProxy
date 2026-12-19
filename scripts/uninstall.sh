#!/usr/bin/env bash
# Stops axproxy and removes its binary, the systemd user service and the
# backend installed by provision-backend.sh. Settings, accounts and logs are
# kept unless --purge is given.
set -euo pipefail

BIN="${HOME}/.local/bin/axproxy"
UNIT="${HOME}/.config/systemd/user/axproxy.service"
BACKEND_DIR="${HOME}/.local/lib/axproxy"
CONFIG_DIR="${HOME}/.config/axproxy"
STATE_DIR="${HOME}/.local/state/axproxy"

usage() {
  echo "usage: uninstall.sh [--purge]"
  echo "  --purge   also delete ${CONFIG_DIR} (settings and accounts) and ${STATE_DIR} (logs)"
}

PURGE=false
case "${1:-}" in
  "") ;;
  --purge) PURGE=true ;;
  -h | --help) usage; exit 0 ;;
  *) usage >&2; exit 2 ;;
esac

if command -v systemctl >/dev/null 2>&1 && systemctl --user show-environment >/dev/null 2>&1; then
  systemctl --user disable --now axproxy.service 2>/dev/null || true
  rm -f "${UNIT}"
  systemctl --user daemon-reload
else
  rm -f "${UNIT}"
fi

# Also stops a daemon that was started with `axproxy start` instead of systemd.
if [[ -x "${BIN}" ]]; then
  "${BIN}" stop >/dev/null 2>&1 || true
fi

rm -f "${BIN}" "${BACKEND_DIR}/cli-proxy-api-plus"
# Older versions created an empty backend/ directory; rmdir leaves anything with content alone.
rmdir "${BACKEND_DIR}/backend" 2>/dev/null || true
rmdir "${BACKEND_DIR}" 2>/dev/null || true

if [[ "${PURGE}" == true ]]; then
  rm -rf "${CONFIG_DIR}" "${STATE_DIR}"
  echo "Deleted ${CONFIG_DIR} and ${STATE_DIR}."
else
  echo "Kept settings and accounts in ${CONFIG_DIR} and logs in ${STATE_DIR}; uninstall.sh --purge deletes them."
fi
echo "Provider logins made through the backend stay in ~/.cli-proxy-api."
echo "Uninstalled axproxy."
