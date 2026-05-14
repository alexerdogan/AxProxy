#!/usr/bin/env bash
set -euo pipefail

BASE_URL="${BASE_URL:-http://127.0.0.1:8317/v1}"
API_KEY="${API_KEY:-}"
MODEL="${MODEL:-}"

if [[ -z "${API_KEY}" ]]; then
  echo "Usage: API_KEY=<token> [BASE_URL=http://127.0.0.1:8317/v1] [MODEL=<model-id>] $0"
  exit 1
fi

echo "[1/2] Checking model list from ${BASE_URL}/models ..."
MODELS_JSON="$(curl -fsS "${BASE_URL}/models" -H "Authorization: Bearer ${API_KEY}")"

MODELS_JSON="${MODELS_JSON}" python3 - <<'PY'
import json, os, sys
raw = os.environ.get("MODELS_JSON", "")
if not raw.strip():
    print("Empty /v1/models response", file=sys.stderr)
    sys.exit(3)
try:
    obj = json.loads(raw)
except json.JSONDecodeError:
    print("Non-JSON /v1/models response:", raw[:200], file=sys.stderr)
    sys.exit(4)
items = obj.get("data", [])
print(f"models returned: {len(items)}")
for m in items[:10]:
    mid = m.get("id", "")
    if mid:
        print(f" - {mid}")
PY

if [[ -z "${MODEL}" ]]; then
  MODEL="$(MODELS_JSON="${MODELS_JSON}" python3 - <<'PY'
import json, os
raw = os.environ.get("MODELS_JSON", "")
obj = json.loads(raw) if raw.strip() else {}
items = obj.get("data", [])
print(items[0].get("id", "") if items else "")
PY
)"
fi

if [[ -z "${MODEL}" ]]; then
  echo "No models available. Ensure provider auth is loaded (e.g., axproxy auth login ...)."
  exit 2
fi

echo "[2/2] Sending test /responses request with model: ${MODEL} ..."
PAYLOAD="$(python3 - <<'PY'
import json
print(json.dumps({
  "model": "__MODEL__",
  "input": "Reply with exactly: ok",
  "stream": False
}))
PY
)"
PAYLOAD="${PAYLOAD/__MODEL__/${MODEL}}"

curl -fsS "${BASE_URL}/responses" \
  -H "Authorization: Bearer ${API_KEY}" \
  -H "Content-Type: application/json" \
  -d "${PAYLOAD}" | python3 -m json.tool

echo "Test completed."
