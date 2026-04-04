## AxProxy (Linux, Ubuntu 22.04+)

AxProxy is a Linux CLI + user-service proxy daemon with provider auth helpers, config composition, and runtime reload support.

### Requirements

- Ubuntu 22.04 or newer
- `build-essential`
- `cmake` (3.16+)
- `curl`, `pkg-config`
- `libcurl4-openssl-dev`

Install dependencies:

```bash
sudo apt update
sudo apt install -y build-essential cmake curl pkg-config libcurl4-openssl-dev
```

---

## Build

```bash
git clone <your-repo-url>
cd <repo>/linux
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/axproxy --help
```

---

## Install (User Scope)

Install binary and systemd user service:

```bash
cd <repo>/linux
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

### Service and logs
```bash
axproxy status
axproxy logs
```

### Config
```bash
axproxy config set proxy.port 8317
axproxy config set backend.port 8318
axproxy config set backend.executable /absolute/path/to/backend-binary
axproxy config set backend.args "--flag1 value1 --flag2 value2"
axproxy config get proxy.port
```

### Auth accounts
```bash
axproxy auth add claude work <token>
axproxy auth disable claude work
axproxy auth enable claude work
axproxy auth next claude
```

### Provider login flows
```bash
axproxy auth login claude
axproxy auth login codex
axproxy auth login copilot
axproxy auth login gemini
axproxy auth login qwen you@example.com
axproxy auth login antigravity
```

---

## Runtime Paths

AxProxy stores runtime state under:

- Config dir: `~/.config/axproxy`
- State dir: `~/.local/state/axproxy`
- PID file: `~/.local/state/axproxy/axproxy.pid`
- Log file: `~/.local/state/axproxy/axproxy.log`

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
cd <repo>/linux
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
  Ensure `backend.executable` is configured and executable:
  ```bash
  axproxy config set backend.executable /absolute/path/to/backend
  ```

- **Port already in use**  
  Change proxy/backend ports with:
  ```bash
  axproxy config set proxy.port <new-port>
  axproxy config set backend.port <new-port>
  ```
