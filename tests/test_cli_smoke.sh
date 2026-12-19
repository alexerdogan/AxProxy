#!/usr/bin/env bash
# CLI checks that need no backend, run in a throwaway HOME: output and exit
# codes, config and auth round trips, read-only commands staying read-only, and
# startup failures being reported by `axproxy start`.
set -euo pipefail

AXPROXY_BIN="$(realpath "${1:-${AXPROXY_BIN:-./axproxy}}")"
if [[ ! -x "${AXPROXY_BIN}" ]]; then
  echo "axproxy binary not executable: ${AXPROXY_BIN}" >&2
  exit 1
fi

TEST_HOME="$(mktemp -d "${TMPDIR:-/tmp}/axproxy-cli-test-XXXXXX")"
export HOME="${TEST_HOME}"
cleanup() {
  "${AXPROXY_BIN}" stop >/dev/null 2>&1 || true
  rm -rf "${TEST_HOME}"
}
trap cleanup EXIT

CONFIG_DIR="${HOME}/.config/axproxy"
failures=0
fail() {
  echo "FAIL: $*" >&2
  failures=$((failures + 1))
}
ax() { "${AXPROXY_BIN}" "$@"; }
free_port() {
  python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()'
}

ax config set proxy.port "$(free_port)" >/dev/null
ax config set backend.port "$(free_port)" >/dev/null

# Basic commands
[[ "$(ax --version)" == "axproxy "* ]] || fail "--version: $(ax --version)"
ax --help | grep -q '^usage:' || fail "--help"
ax -h >/dev/null || fail "-h"
if ax no-such-command >/dev/null 2>&1; then fail "unknown command accepted"; fi
[[ "$(ax status)" == "stopped" ]] || fail "status: $(ax status)"
if ax stop >/dev/null 2>&1; then fail "stop succeeded with no daemon"; fi

# Config round trip
ax config set some.key "a value" >/dev/null
[[ "$(ax config get some.key)" == "a value" ]] || fail "config get"
ax config | grep -qx 'some.key=a value' || fail "config list"
ax config unset some.key >/dev/null || fail "config unset"
[[ -z "$(ax config get some.key)" ]] || fail "config unset left the key"
if ax config unset some.key >/dev/null 2>&1; then fail "unset of a missing key succeeded"; fi
[[ "$(stat -c %a "${CONFIG_DIR}/runtime.conf")" == 600 ]] || fail "runtime.conf is not private"

# Auth: keys come from stdin, never from the command line
printf 'sk-from-stdin\n' | ax auth add custom-one work >/dev/null || fail "auth add from stdin"
ax auth list | grep -qx 'custom-one work active' || fail "auth list: $(ax auth list)"
grep -q 'sk-from-stdin' "${CONFIG_DIR}/auth.db" || fail "token not stored"
if printf 'x\n' | ax auth add copilot work >/dev/null 2>&1; then fail "auth add accepted an OAuth provider alias"; fi
if printf 'x\n' | ax auth add github-copilot work >/dev/null 2>&1; then fail "auth add accepted an OAuth provider"; fi
if printf '\n' | ax auth add custom-two work >/dev/null 2>&1; then fail "auth add accepted an empty key"; fi
ax auth disable custom-one work >/dev/null || fail "auth disable"
ax auth list | grep -qx 'custom-one work disabled' || fail "auth disable not listed"
ax auth enable custom-one work >/dev/null || fail "auth enable"
[[ "$(ax auth next custom-one)" == "custom-one work" ]] || fail "auth next"
ax auth remove custom-one work >/dev/null || fail "auth remove"
[[ -z "$(ax auth list)" ]] || fail "auth remove left the account"
if ax auth frobnicate >/dev/null 2>&1; then fail "unknown auth command accepted"; fi

# Read-only commands neither write the merged config nor generate a key
if ax health >/dev/null 2>&1; then fail "health succeeded without a backend"; fi
ax providers | grep -q '^providers:' || fail "providers"
doctor_out="$(ax doctor 2>&1 || true)"
if ax doctor >/dev/null 2>&1; then fail "doctor passed without a backend"; fi
grep -q '^  config: ok$' <<<"${doctor_out}" || fail "doctor config line: ${doctor_out}"
grep -q '^  backend_health: not ready' <<<"${doctor_out}" || fail "doctor health line: ${doctor_out}"
[[ ! -e "${CONFIG_DIR}/merged-config.yaml" ]] || fail "a read-only command wrote merged-config.yaml"
[[ -z "$(ax config get proxy.local_api_key)" ]] || fail "a read-only command generated a local key"

# A missing explicit base config is an error, not an empty config
ax config set config.base "${HOME}/missing-base.yaml" >/dev/null
doctor_out="$(ax doctor 2>&1 || true)"
grep -q 'config: error: config.base points to a missing file' <<<"${doctor_out}" || fail "doctor missing base: ${doctor_out}"
if out="$(ax start 2>&1)"; then fail "start succeeded with a missing config.base"; fi
[[ "${out}" == *"config.base points to a missing file"* ]] || fail "start error for a missing base: ${out}"
ax config unset config.base >/dev/null

# A backend that cannot be executed is reported by start itself
ax config set backend.executable "${HOME}/no-such-backend" >/dev/null
if out="$(ax start 2>&1)"; then fail "start succeeded without a backend"; fi
[[ "${out}" == *"cannot run backend ${HOME}/no-such-backend"* ]] || fail "start error for a missing backend: ${out}"
[[ "$(ax status)" == "stopped" ]] || fail "status after a failed start: $(ax status)"
grep -q 'cannot run backend' "${HOME}/.local/state/axproxy/axproxy.log" || fail "startup error not logged"

if (( failures > 0 )); then
  echo "${failures} check(s) failed" >&2
  exit 1
fi
echo "ok"
