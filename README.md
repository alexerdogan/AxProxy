## AxProxy (Linux, Ubuntu 22.04+)

AxProxy is a Linux CLI + user-service proxy daemon that runs a local gateway on `127.0.0.1` and manages a `cli-proxy-api-plus` backend process, auth flows, config composition, runtime reload, and health checks.

### Requirements

- Ubuntu 22.04 or newer
- `build-essential`
- `cmake` (3.16+)
- `curl`, `pkg-config`
- `libcurl4-openssl-dev`
- `libyaml-cpp-dev`

Install dependencies:

```bash
sudo apt update
sudo apt install -y build-essential cmake curl pkg-config libcurl4-openssl-dev libyaml-cpp-dev
```

---

## Build

```bash
git clone <your-repo-url>
cd <repo>
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/axproxy --help
```

---

## Install (User Scope)

Install binary and systemd user service:

```bash
cd <repo>
./scripts/install.sh
```

This installs:

- Binary: `~/.local/bin/axproxy`
- Service: `~/.config/systemd/user/axproxy.service`

Enable and start:

```bash
systemctl --user daemon-reload
systemctl --user enable --now axproxy.service
systemctl --user status axproxy.service
```

---

## Quick Usage

### Start in foreground
```bash
axproxy start --foreground
```

### Service, logs, and diagnostics
```bash
axproxy status
axproxy logs
axproxy health
axproxy providers
axproxy doctor
```

### Config
```bash
axproxy config set proxy.port 8317
axproxy config set backend.port 8318
axproxy config set backend.executable /absolute/path/to/backend-binary
axproxy config set backend.args "--flag1 value1 --flag2 value2"
axproxy config set config.base /absolute/path/to/config.example.yaml
axproxy config get proxy.port
```

### Auth accounts
For OAuth-managed providers (`claude`, `codex`, `github-copilot`/`copilot`, `gemini`, `qwen`, `antigravity`), use login flow instead of storing tokens with `auth add`.

```bash
axproxy auth add custom-provider work <api-key>
axproxy auth disable custom-provider work
axproxy auth enable custom-provider work
axproxy auth next custom-provider
```

### Provider login flows
```bash
axproxy auth login claude
axproxy auth login codex
axproxy auth login github-copilot
axproxy auth login gemini
axproxy auth login qwen you@example.com
axproxy auth login antigravity
```

---

## Runtime Paths

AxProxy stores runtime state under:

- Config dir: `~/.config/axproxy`
- State dir: `~/.local/state/axproxy`
- Runtime config: `~/.config/axproxy/runtime.conf`
- Base config: `~/.config/axproxy/base-config.yaml`
- Merged config: `~/.config/axproxy/merged-config.yaml`
- Auth store (custom providers / ZAI): `~/.config/axproxy/auth.db`
- PID file: `~/.local/state/axproxy/axproxy.pid`
- Log file: `~/.local/state/axproxy/axproxy.log`

OAuth provider credentials are managed by backend auth files under `~/.cli-proxy-api`.

---

## Uninstall

```bash
cd <repo>/linux
./scripts/uninstall.sh
```

---

## Development

Debug build + tests:

```bash
cd <repo>
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j
ctest --test-dir build --output-on-failure
```

---

## Troubleshooting

- **`axproxy: command not found`**  
  Add `~/.local/bin` to your `PATH`, or run with full path:  
  `~/.local/bin/axproxy`.

- **systemd user service not starting**  
  Check logs:
  ```bash
  journalctl --user -u axproxy.service -n 200 --no-pager
  ```

- **Backend auth/login commands fail immediately**  
  Ensure `backend.executable` and `config.base` are configured correctly:
  ```bash
  axproxy config set backend.executable /absolute/path/to/cli-proxy-api-plus
  axproxy config set config.base /absolute/path/to/config.example.yaml
  axproxy doctor
  ```

- **401 Invalid API key from local gateway**  
  Use the generated local key from runtime config as your client Bearer key:
  ```bash
  axproxy config get proxy.local_api_key
  ```

- **No models returned from `/v1/models`**  
  Complete provider login and ensure backend auth files exist:
  ```bash
  axproxy auth login github-copilot
  ls -la ~/.cli-proxy-api
  axproxy providers
  ```

- **Port already in use**  
  Change proxy/backend ports with:
  ```bash
  axproxy config set proxy.port <new-port>
  axproxy config set backend.port <new-port>
  ```
