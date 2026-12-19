#!/usr/bin/env bash
# Builds axproxy, installs it as ~/.local/bin/axproxy and enables the systemd
# user service. Settings in ~/.config/axproxy are left as they are.
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${AXPROXY_BUILD_DIR:-${ROOT_DIR}/build}"
BIN_DIR="${HOME}/.local/bin"
UNIT_DIR="${HOME}/.config/systemd/user"
BACKEND_TARGET="${HOME}/.local/lib/axproxy/cli-proxy-api-plus"

usage() {
  cat <<'EOF'
usage: install.sh [--backend-url <url> --backend-sha256 <hex> | --backend-file <path>] [--no-service]

Builds axproxy in build/ (or $AXPROXY_BUILD_DIR), installs ~/.local/bin/axproxy
and enables the systemd user service without starting it.

  --backend-url <url>, --backend-sha256 <hex>, --backend-file <path>
                  also install the backend with scripts/provision-backend.sh
  --no-service    do not install the systemd user service
EOF
}

PROVISION_ARGS=()
SERVICE=true
while (($# > 0)); do
  case "$1" in
    --backend-url | --backend-sha256 | --backend-file)
      if (($# < 2)); then
        echo "install.sh: $1 needs a value" >&2
        exit 2
      fi
      PROVISION_ARGS+=("--${1#--backend-}" "$2")
      shift 2
      ;;
    --no-service) SERVICE=false; shift ;;
    -h | --help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
  esac
done

cmake -S "${ROOT_DIR}" -B "${BUILD_DIR}" -DCMAKE_BUILD_TYPE=Release
cmake --build "${BUILD_DIR}" -j "$(nproc)"

mkdir -p "${BIN_DIR}"
# Replace through a rename so a running axproxy keeps its executable.
install -m 0755 "${BUILD_DIR}/axproxy" "${BIN_DIR}/.axproxy.new"
mv -f "${BIN_DIR}/.axproxy.new" "${BIN_DIR}/axproxy"
echo "Installed $("${BIN_DIR}/axproxy" --version) at ${BIN_DIR}/axproxy."

if ((${#PROVISION_ARGS[@]} > 0)); then
  "${ROOT_DIR}/scripts/provision-backend.sh" --force "${PROVISION_ARGS[@]}"
fi

configured_backend="$("${BIN_DIR}/axproxy" config get backend.executable)"
if [[ -n "${configured_backend}" ]]; then
  echo "Backend: ${configured_backend} (from backend.executable)"
elif [[ -x "${BACKEND_TARGET}" ]]; then
  echo "Backend: ${BACKEND_TARGET}"
elif command -v cli-proxy-api-plus >/dev/null 2>&1; then
  echo "Backend: $(command -v cli-proxy-api-plus) (from PATH)"
else
  echo "No backend found. Install one before starting axproxy, for example:"
  echo "  ${ROOT_DIR}/scripts/provision-backend.sh --url <release-asset-url> --sha256 <checksum>"
  echo "  ${ROOT_DIR}/scripts/provision-backend.sh --file /path/to/cli-proxy-api-plus"
  echo "or use a binary where it is: axproxy config set backend.executable /path/to/cli-proxy-api-plus"
fi

if [[ "${SERVICE}" == true ]]; then
  if command -v systemctl >/dev/null 2>&1 && systemctl --user show-environment >/dev/null 2>&1; then
    mkdir -p "${UNIT_DIR}"
    install -m 0644 "${ROOT_DIR}/systemd/axproxy.service" "${UNIT_DIR}/axproxy.service"
    systemctl --user daemon-reload
    systemctl --user enable axproxy.service
    echo "Enabled the axproxy user service. Start it with: systemctl --user start axproxy"
    if [[ "$("${BIN_DIR}/axproxy" status 2>/dev/null)" == running* ]] &&
      ! systemctl --user is-active --quiet axproxy.service; then
      echo "axproxy is already running outside systemd; run 'axproxy stop' before starting the service."
    fi
  else
    echo "systemd user services are not available here; start axproxy with: axproxy start"
  fi
fi

case ":${PATH}:" in
  *":${BIN_DIR}:"*) ;;
  *) echo "Note: ${BIN_DIR} is not on your PATH." ;;
esac
