#!/usr/bin/env bash
# End-to-end daemon test against a fake backend (tests/fake_backend.py), in a
# throwaway HOME on free ports: background start and readiness, single
# instance, authentication and forwarding, reloads with and without a backend
# restart, keeping the last good configuration, SIGHUP, crash recovery, stop
# with SIGKILL escalation, startup errors, and foreground mode.
set -euo pipefail

AXPROXY_BIN="$(realpath "${1:-${AXPROXY_BIN:-./axproxy}}")"
FAKE_BACKEND_SRC="$(realpath "${2:-$(dirname "${BASH_SOURCE[0]}")/fake_backend.py}")"

TEST_HOME="$(mktemp -d "${TMPDIR:-/tmp}/axproxy-daemon-test-XXXXXX")"
export HOME="${TEST_HOME}"
LOG="${HOME}/.local/state/axproxy/axproxy.log"
PID_FILE="${HOME}/.local/state/axproxy/axproxy.pid"
MERGED="${HOME}/.config/axproxy/merged-config.yaml"
BACKEND_PIDS=()
EXTRA_PIDS=()

cleanup() {
  rm -f "${HOME}/fake-backend-ignore-term"
  "${AXPROXY_BIN}" stop >/dev/null 2>&1 || true
  local pid
  for pid in "${EXTRA_PIDS[@]}" "${BACKEND_PIDS[@]}"; do kill -KILL "${pid}" 2>/dev/null || true; done
  rm -rf "${TEST_HOME}"
}
trap cleanup EXIT

fail() {
  echo "FAIL: $*" >&2
  if [[ -f "${LOG}" ]]; then
    echo "--- last lines of ${LOG}" >&2
    tail -n 40 "${LOG}" >&2
  fi
  exit 1
}
ax() { "${AXPROXY_BIN}" "$@"; }

wait_for() {  # wait_for <seconds> <command...>
  local deadline=$((SECONDS + $1))
  shift
  until "$@"; do
    ((SECONDS < deadline)) || return 1
    sleep 0.1
  done
}

free_port() {
  python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()'
}
json_field() { python3 -c 'import json, sys; print(json.loads(sys.argv[1])[sys.argv[2]])' "$1" "$2"; }
log_count() { grep -c -- "$1" "${LOG}" 2>/dev/null || true; }
count_above() { (($(log_count "$1") > $2)); }
not_running() {  # true once the process is gone or a zombie
  local state
  state="$(sed -n 's/^[0-9]* (.*) \(.\).*/\1/p' "/proc/$1/stat" 2>/dev/null)" || return 0
  [[ -z "${state}" || "${state}" == Z ]]
}
port_open() { (exec 3<>"/dev/tcp/127.0.0.1/$1") 2>/dev/null; }

proxy_get() {
  curl -sS --max-time 15 -H "Authorization: Bearer ${KEY}" "http://127.0.0.1:${PROXY_PORT}/v1/models"
}
backend_on_port() {
  local response
  response="$(proxy_get 2>/dev/null)" && [[ "$(json_field "${response}" port)" == "$1" ]]
}
backend_other_than() {
  local response
  response="$(proxy_get 2>/dev/null)" && [[ "$(json_field "${response}" pid)" != "$1" ]]
}
current_backend_pid() {
  local response
  response="$(proxy_get)" || fail "request through the proxy failed"
  json_field "${response}" pid
}
# Sends requests until stop_load; every failed or non-echo response is recorded in $1.
start_load() {
  LOAD_LOG="$1"
  : >"${LOAD_LOG}"
  rm -f "${HOME}/stop-load"
  (
    while [[ ! -e "${HOME}/stop-load" ]]; do
      if ! r="$(proxy_get 2>&1)"; then
        echo "request failed: ${r}" >>"${LOAD_LOG}"
      elif [[ "${r}" != *'"pid"'* ]]; then
        echo "unexpected response: ${r}" >>"${LOAD_LOG}"
      fi
      sleep 0.05
    done
  ) &
  LOAD_PID=$!
  EXTRA_PIDS+=("${LOAD_PID}")
}
stop_load() {
  touch "${HOME}/stop-load"
  wait "${LOAD_PID}" || true
}

PROXY_PORT="$(free_port)"
BACKEND_PORT="$(free_port)"
BACKEND_PORT2="$(free_port)"
while [[ "${BACKEND_PORT}" == "${PROXY_PORT}" ]]; do BACKEND_PORT="$(free_port)"; done
while [[ "${BACKEND_PORT2}" == "${PROXY_PORT}" || "${BACKEND_PORT2}" == "${BACKEND_PORT}" ]]; do BACKEND_PORT2="$(free_port)"; done

FAKE_BACKEND="${HOME}/fake-backend"
cp "${FAKE_BACKEND_SRC}" "${FAKE_BACKEND}"
chmod +x "${FAKE_BACKEND}"

ax config set proxy.port "${PROXY_PORT}" >/dev/null
ax config set backend.port "${BACKEND_PORT}" >/dev/null
ax config set backend.executable "${FAKE_BACKEND}" >/dev/null
ax config set backend.health.require_version true >/dev/null
ax config set backend.stop_grace_ms 1000 >/dev/null

echo "[1] background start returns once the proxy is ready"
out="$(ax start)" || fail "start failed: ${out}"
[[ "${out}" =~ ^started\ daemon\ pid=([0-9]+)$ ]] || fail "unexpected start output: ${out}"
DAEMON_PID="${BASH_REMATCH[1]}"
[[ "$(ax status)" == "running pid=${DAEMON_PID}" ]] || fail "status: $(ax status)"
[[ "$(ps -o sid= -p "${DAEMON_PID}" | tr -d ' ')" == "${DAEMON_PID}" ]] || fail "daemon is not detached into its own session"
grep -q "proxy listening on 127.0.0.1:${PROXY_PORT}" "${LOG}" || fail "readiness not logged"
KEY="$(ax config get proxy.local_api_key)"
[[ "${KEY}" == axp_* ]] || fail "no local key generated"
[[ "$(stat -c %a "${HOME}/.config/axproxy/merged-config.yaml")" == 600 ]] || fail "merged config is not private"
# Later steps count reloads, so the daemon's own startup writes must not cause one.
sleep 0.6
[[ "$(log_count "configuration reloaded")" == 0 ]] || fail "the daemon reloaded without a configuration change"

echo "[2] a second daemon is refused"
if out="$(ax start 2>&1)"; then fail "second start succeeded"; fi
[[ "${out}" == *"already running (pid ${DAEMON_PID})"* ]] || fail "second start: ${out}"
if out="$(ax start --foreground 2>&1)"; then fail "second foreground start succeeded"; fi

echo "[3] requests are authenticated and forwarded"
code="$(curl -s -o /dev/null -w '%{http_code}' "http://127.0.0.1:${PROXY_PORT}/v1/models")"
[[ "${code}" == 401 ]] || fail "expected 401 without a key, got ${code}"
BACKEND_PID="$(current_backend_pid)"
BACKEND_PIDS+=("${BACKEND_PID}")
[[ "$(json_field "$(proxy_get)" port)" == "${BACKEND_PORT}" ]] || fail "backend not on port ${BACKEND_PORT}"
ax doctor >/dev/null || fail "doctor reports issues while running: $(ax doctor)"
[[ "$(ax health)" == *"version=fake-1.0"* ]] || fail "health: $(ax health)"
server_id() { sed -n 's/^  server-id: //p' "${MERGED}"; }
SERVER_ID="$(server_id)"
[[ -n "${SERVER_ID}" ]] || fail "the fake backend recorded no server id"

echo "[4] proxy-only settings reload without restarting the backend"
reloads="$(log_count "configuration reloaded")"
ax config set proxy.strip_cache_control true >/dev/null
wait_for 10 count_above "configuration reloaded" "${reloads}" || fail "no reload after config set"
body='{"model":"claude-x","messages":[{"role":"user","content":[{"type":"text","text":"hi","cache_control":{"type":"ephemeral"}}]}]}'
response="$(curl -sS --max-time 15 -H "Authorization: Bearer ${KEY}" -H 'Content-Type: application/json' \
  -d "${body}" "http://127.0.0.1:${PROXY_PORT}/v1/messages")" || fail "POST through the proxy failed"
[[ "${response}" != *cache_control* ]] || fail "cache_control not stripped after the reload: ${response}"
[[ "$(json_field "${response}" pid)" == "${BACKEND_PID}" ]] || fail "backend restarted for a proxy-only setting"
[[ "$(server_id)" == "${SERVER_ID}" ]] || fail "the backend's server id was lost on reload"

echo "[5] a backend port change restarts the backend without failing requests"
start_load "${HOME}/restart-load.log"
sleep 0.3
ax config set backend.port "${BACKEND_PORT2}" >/dev/null
wait_for 20 backend_on_port "${BACKEND_PORT2}" || fail "backend did not move to port ${BACKEND_PORT2}"
sleep 0.3
stop_load
[[ ! -s "${LOAD_LOG}" ]] || fail "requests failed during the restart: $(head -n 5 "${LOAD_LOG}")"
NEW_PID="$(current_backend_pid)"
BACKEND_PIDS+=("${NEW_PID}")
[[ "${NEW_PID}" != "${BACKEND_PID}" ]] || fail "backend pid unchanged after the restart"
wait_for 5 not_running "${BACKEND_PID}" || fail "old backend ${BACKEND_PID} still running"
BACKEND_PID="${NEW_PID}"
[[ "$(server_id)" == "${SERVER_ID}" ]] || fail "the backend's server id changed with the restart"

echo "[6] an invalid configuration keeps the last good one"
failed_reloads="$(log_count "configuration reload failed")"
ax config set config.base "${HOME}/missing-base.yaml" >/dev/null
wait_for 10 count_above "configuration reload failed" "${failed_reloads}" || fail "reload failure not logged"
not_running "${DAEMON_PID}" && fail "daemon exited on an invalid configuration"
[[ "$(current_backend_pid)" == "${BACKEND_PID}" ]] || fail "backend restarted on an invalid configuration"
reloads="$(log_count "configuration reloaded")"
ax config unset config.base >/dev/null
wait_for 10 count_above "configuration reloaded" "${reloads}" || fail "no reload after fixing the configuration"

echo "[7] SIGHUP reloads the configuration"
reloads="$(log_count "configuration reloaded")"
kill -HUP "${DAEMON_PID}"
wait_for 10 count_above "configuration reloaded" "${reloads}" || fail "SIGHUP did not reload"

echo "[8] a crashed backend is restarted"
ready="$(log_count "backend ready")"
kill -KILL "${BACKEND_PID}"
wait_for 20 count_above "backend ready" "${ready}" || fail "backend not restarted after a crash"
wait_for 5 backend_other_than "${BACKEND_PID}" || fail "requests do not reach the restarted backend"
grep -q "exited (killed by signal 9" "${LOG}" || fail "crash not logged"
BACKEND_PID="$(current_backend_pid)"
BACKEND_PIDS+=("${BACKEND_PID}")

echo "[9] stop waits for shutdown and kills a backend that ignores SIGTERM"
touch "${HOME}/fake-backend-ignore-term"
out="$(ax stop)" || fail "stop failed: ${out}"
[[ "${out}" == *stopped ]] || fail "stop output: ${out}"
wait_for 5 not_running "${DAEMON_PID}" || fail "daemon still running after stop"
not_running "${BACKEND_PID}" || fail "backend still running after stop"
[[ ! -e "${PID_FILE}" ]] || fail "pid file left behind"
[[ "$(ax status)" == "stopped" ]] || fail "status after stop: $(ax status)"
grep -q "ignored SIGTERM for 1000 ms and was killed" "${LOG}" || fail "SIGKILL escalation not logged"
grep -q "axproxy stopped" "${LOG}" || fail "shutdown not logged"
rm -f "${HOME}/fake-backend-ignore-term"

echo "[10] startup errors are reported by start"
ax config set config.base "${HOME}/missing-base.yaml" >/dev/null
if out="$(ax start 2>&1)"; then fail "start succeeded with a missing config.base"; fi
[[ "${out}" == *"config.base points to a missing file"* ]] || fail "start error: ${out}"
ax config unset config.base >/dev/null
python3 -c 'import socket, sys, time
s = socket.socket(); s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
s.bind(("127.0.0.1", int(sys.argv[1]))); s.listen(); time.sleep(60)' "${BACKEND_PORT2}" &
EXTRA_PIDS+=("$!")
wait_for 5 port_open "${BACKEND_PORT2}" || fail "could not occupy port ${BACKEND_PORT2}"
if out="$(ax start 2>&1)"; then fail "start succeeded with the backend port taken"; fi
[[ "${out}" == *"backend port ${BACKEND_PORT2} is already in use"* ]] || fail "start error: ${out}"
kill "${EXTRA_PIDS[-1]}" 2>/dev/null || true
wait_for 5 bash -c "! (exec 3<>/dev/tcp/127.0.0.1/${BACKEND_PORT2}) 2>/dev/null" || fail "port ${BACKEND_PORT2} still taken"
[[ "$(ax status)" == "stopped" ]] || fail "status after failed starts: $(ax status)"

echo "[11] foreground mode stops cleanly on SIGTERM"
# Started directly (not through the ax function) so that $! is the daemon itself.
listening="$(log_count "proxy listening on")"
"${AXPROXY_BIN}" start --foreground >/dev/null 2>&1 &
FOREGROUND_PID=$!
EXTRA_PIDS+=("${FOREGROUND_PID}")
wait_for 15 count_above "proxy listening on" "${listening}" || fail "foreground daemon did not start"
backend_on_port "${BACKEND_PORT2}" || fail "foreground daemon does not forward to port ${BACKEND_PORT2}"
BACKEND_PID="$(current_backend_pid)"
BACKEND_PIDS+=("${BACKEND_PID}")
kill -TERM "${FOREGROUND_PID}"
rc=0
wait "${FOREGROUND_PID}" || rc=$?
[[ "${rc}" == 0 ]] || fail "foreground daemon exited with ${rc}"
not_running "${BACKEND_PID}" || fail "backend still running after the foreground daemon stopped"

echo "ok"
