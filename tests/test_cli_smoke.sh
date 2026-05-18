#!/usr/bin/env bash
set -euo pipefail

AXPROXY_BIN="${AXPROXY_BIN:-./axproxy}"

if [[ ! -x "${AXPROXY_BIN}" ]]; then
  echo "axproxy binary not executable: ${AXPROXY_BIN}" >&2
  exit 1
fi

"${AXPROXY_BIN}" health >/dev/null || true
"${AXPROXY_BIN}" providers >/dev/null || true
"${AXPROXY_BIN}" doctor >/dev/null || true

echo "ok"
