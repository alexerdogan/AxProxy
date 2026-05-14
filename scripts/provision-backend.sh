#!/usr/bin/env bash
set -euo pipefail

BACKEND_URL_DEFAULT="https://github.com/router-for-me/CLIProxyAPIPlus/releases/latest/download/cli-proxy-api-plus-linux-amd64"
BACKEND_URL_FALLBACK="https://github.com/automazeio/cli-proxy-api-plus/releases/latest/download/cli-proxy-api-plus-linux-amd64"
BACKEND_URL="${AXPROXY_BACKEND_URL:-${BACKEND_URL_DEFAULT}}"
BACKEND_DIR="${HOME}/.local/lib/axproxy"
BACKEND_PATH="${BACKEND_DIR}/cli-proxy-api-plus"
HEALTH_PATH="${AXPROXY_BACKEND_HEALTH_PATH:-/healthz}"
TIMEOUT_SECONDS="${AXPROXY_BACKEND_HEALTH_TIMEOUT_SECONDS:-5}"

mkdir -p "${BACKEND_DIR}"

if [ ! -x "${BACKEND_PATH}" ]; then
  echo "Provisioning backend from: ${BACKEND_URL}"
  if ! curl -fL "${BACKEND_URL}" -o "${BACKEND_PATH}"; then
    echo "Primary backend URL failed, trying fallback: ${BACKEND_URL_FALLBACK}"
    curl -fL "${BACKEND_URL_FALLBACK}" -o "${BACKEND_PATH}"
  fi
  chmod +x "${BACKEND_PATH}"
  echo "Provisioned backend: ${BACKEND_PATH}"
else
  echo "Backend already provisioned: ${BACKEND_PATH}"
fi

if "${BACKEND_PATH}" -h >/dev/null 2>&1; then
  echo "Backend binary is runnable: ${BACKEND_PATH}"
else
  echo "Warning: backend binary did not respond to -h"
fi

PORT="$(python3 - <<'PY'
import socket
s = socket.socket()
s.bind(('127.0.0.1', 0))
print(s.getsockname()[1])
s.close()
PY
)"

if [ -n "${PORT}" ]; then
  TMP_CONFIG="$(mktemp /tmp/axproxy-provision-config.XXXXXX.yaml)"
  cat >"${TMP_CONFIG}" <<EOF
host: '127.0.0.1'
port: ${PORT}
auth-dir: '~/.cli-proxy-api'
api-keys:
  - axproxy-provision-check
EOF

  "${BACKEND_PATH}" -config "${TMP_CONFIG}" >/tmp/axproxy-backend-provision.log 2>&1 &
  PID=$!
  cleanup() {
    kill "${PID}" >/dev/null 2>&1 || true
    rm -f "${TMP_CONFIG}" >/dev/null 2>&1 || true
  }
  trap cleanup EXIT

  for _ in $(seq 1 25); do
    if curl -fsS --max-time "${TIMEOUT_SECONDS}" "http://127.0.0.1:${PORT}${HEALTH_PATH}" >/tmp/axproxy-backend-health.json 2>/dev/null; then
      echo "Backend health check ok: http://127.0.0.1:${PORT}${HEALTH_PATH}"
      if curl -fsSI --max-time "${TIMEOUT_SECONDS}" "http://127.0.0.1:${PORT}${HEALTH_PATH}" | tr -d '\r' | grep -i '^X-CPA-VERSION:' >/dev/null; then
        echo "Backend version header detected"
      else
        echo "Warning: backend health endpoint missing X-CPA-VERSION header"
      fi
      exit 0
    fi
    sleep 0.2
  done

  echo "Warning: backend health check did not pass during provisioning"
fi
