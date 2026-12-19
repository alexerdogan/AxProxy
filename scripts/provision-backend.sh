#!/usr/bin/env bash
# Installs the backend that axproxy runs at ~/.local/lib/axproxy/cli-proxy-api-plus,
# where axproxy finds it without any configuration. The backend comes from an
# https URL, verified against a SHA-256 checksum you supply, or from a file on
# disk. Before installing it, the script starts it once on a free port with a
# throwaway configuration and checks its health endpoint.
set -euo pipefail

TARGET_DIR="${HOME}/.local/lib/axproxy"
TARGET="${TARGET_DIR}/cli-proxy-api-plus"
HEALTH_PATH="${AXPROXY_BACKEND_HEALTH_PATH:-/healthz}"

usage() {
  cat <<'EOF'
usage: provision-backend.sh --url <url> --sha256 <hex> [--force] [--skip-check]
       provision-backend.sh --file <path> [--sha256 <hex>] [--force] [--skip-check]

Installs the backend at ~/.local/lib/axproxy/cli-proxy-api-plus.

  --url <url>      https URL of a release asset: the backend binary, or a
                   .tar.gz/.tgz archive that contains it
  --sha256 <hex>   expected SHA-256 of the download or file (required with --url)
  --file <path>    a backend binary or .tar.gz/.tgz archive already on disk
  --force          replace an installed backend
  --skip-check     install without starting the backend first

AXPROXY_BACKEND_URL, AXPROXY_BACKEND_SHA256 and AXPROXY_BACKEND_FILE are used
when the matching option is not given.
EOF
}

die() {
  echo "provision-backend: $*" >&2
  exit 1
}

URL="${AXPROXY_BACKEND_URL:-}"
SHA256="${AXPROXY_BACKEND_SHA256:-}"
FILE="${AXPROXY_BACKEND_FILE:-}"
FORCE=false
CHECK=true

while (($# > 0)); do
  case "$1" in
    --url | --sha256 | --file)
      (($# >= 2)) || die "$1 needs a value"
      case "$1" in
        --url) URL="$2" ;;
        --sha256) SHA256="$2" ;;
        --file) FILE="$2" ;;
      esac
      shift 2
      ;;
    --force) FORCE=true; shift ;;
    --skip-check) CHECK=false; shift ;;
    -h | --help) usage; exit 0 ;;
    *) usage >&2; exit 2 ;;
  esac
done

if [[ -n "${URL}" && -n "${FILE}" ]]; then
  die "use either --url or --file, not both"
fi
if [[ -z "${URL}" && -z "${FILE}" ]]; then
  usage >&2
  die "no backend given. axproxy does not ship one: pass a release asset you trust with --url and --sha256, or a binary you already have with --file"
fi
if [[ -n "${URL}" && -z "${SHA256}" ]]; then
  die "--url needs --sha256 so that the download can be verified"
fi
if [[ -n "${SHA256}" ]]; then
  SHA256="${SHA256,,}"
  [[ "${SHA256}" =~ ^[0-9a-f]{64}$ ]] || die "--sha256 must be 64 hexadecimal characters"
fi
if [[ -e "${TARGET}" && "${FORCE}" != true ]]; then
  echo "A backend is already installed at ${TARGET}; use --force to replace it."
  exit 0
fi

WORK="$(mktemp -d "${TMPDIR:-/tmp}/axproxy-provision.XXXXXX")"
BACKEND_PID=""
cleanup() {
  if [[ -n "${BACKEND_PID}" ]]; then
    kill "${BACKEND_PID}" 2>/dev/null || true
    wait "${BACKEND_PID}" 2>/dev/null || true
  fi
  rm -rf "${WORK}"
}
trap cleanup EXIT

if [[ -n "${URL}" ]]; then
  [[ "${URL}" == https://* ]] || die "--url must be an https URL"
  name="${URL%%[?#]*}"
  name="${name##*/}"
  SOURCE="${WORK}/download-${name:-backend}"
  echo "Downloading ${URL}"
  curl -fL --proto '=https' --tlsv1.2 --retry 3 --output "${SOURCE}" "${URL}" || die "download failed"
else
  [[ -f "${FILE}" ]] || die "no such file: ${FILE}"
  SOURCE="${FILE}"
fi

if [[ -n "${SHA256}" ]]; then
  actual="$(sha256sum "${SOURCE}" | cut -d ' ' -f 1)"
  [[ "${actual}" == "${SHA256}" ]] || die "checksum mismatch for ${SOURCE}: expected ${SHA256}, got ${actual}"
  echo "Checksum verified."
fi

case "${SOURCE}" in
  *.tar.gz | *.tgz)
    mkdir "${WORK}/archive"
    tar -xzf "${SOURCE}" -C "${WORK}/archive" --no-same-owner || die "cannot extract ${SOURCE}"
    BINARY="$(find "${WORK}/archive" -type f -name cli-proxy-api-plus -print -quit)"
    if [[ -z "${BINARY}" ]]; then
      BINARY="$(find "${WORK}/archive" -type f -name cli-proxy-api -print -quit)"
      [[ -n "${BINARY}" ]] || die "the archive contains no cli-proxy-api-plus or cli-proxy-api binary"
      echo "The archive contains cli-proxy-api (not cli-proxy-api-plus); installing it as the backend."
    fi
    ;;
  *) BINARY="${SOURCE}" ;;
esac

CANDIDATE="${WORK}/cli-proxy-api-plus"
install -m 0755 "${BINARY}" "${CANDIDATE}"

check_backend() {
  command -v python3 >/dev/null 2>&1 || die "python3 is needed to pick a free port for the check; use --skip-check to install without it"
  local dir="${WORK}/check" port headers version
  mkdir -p "${dir}/auth"
  port="$(python3 -c 'import socket; s = socket.socket(); s.bind(("127.0.0.1", 0)); print(s.getsockname()[1]); s.close()')"
  cat >"${dir}/config.yaml" <<EOF
host: '127.0.0.1'
port: ${port}
auth-dir: '${dir}/auth'
api-keys:
  - axproxy-provision-check
EOF
  # Run from the scratch directory so files the backend creates end up there.
  (cd "${dir}" && exec "${CANDIDATE}" --config "${dir}/config.yaml") >"${dir}/backend.log" 2>&1 &
  BACKEND_PID=$!

  headers="${dir}/headers"
  local healthy=false
  for _ in $(seq 1 50); do
    if curl -fsS --max-time 2 -D "${headers}" -o /dev/null "http://127.0.0.1:${port}${HEALTH_PATH}" 2>/dev/null; then
      healthy=true
      break
    fi
    kill -0 "${BACKEND_PID}" 2>/dev/null || break
    sleep 0.2
  done
  kill "${BACKEND_PID}" 2>/dev/null || true
  wait "${BACKEND_PID}" 2>/dev/null || true
  BACKEND_PID=""

  if [[ "${healthy}" != true ]]; then
    echo "The backend did not answer http://127.0.0.1:${port}${HEALTH_PATH}. Its last output:" >&2
    tail -n 20 "${dir}/backend.log" >&2
    die "health check failed; nothing was installed"
  fi
  version="$(tr -d '\r' <"${headers}" | grep -i '^x-cpa-version:' | head -n 1 | cut -d ':' -f 2- | tr -d ' ')" || true
  if [[ -n "${version}" ]]; then
    echo "Health check passed (backend version ${version})."
  else
    echo "Health check passed. The backend sends no X-CPA-VERSION header, so leave backend.health.require_version off."
  fi
}

if [[ "${CHECK}" == true ]]; then
  check_backend
fi

mkdir -p "${TARGET_DIR}"
chmod 700 "${TARGET_DIR}"
# Replace through a rename so a running backend keeps its executable.
install -m 0755 "${CANDIDATE}" "${TARGET}.new"
mv -f "${TARGET}.new" "${TARGET}"
echo "Installed the backend at ${TARGET}."
echo "A running axproxy uses it after a restart: axproxy stop && axproxy start (or systemctl --user restart axproxy)."
