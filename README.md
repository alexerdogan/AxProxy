# AxProxy

AxProxy is a Linux daemon and CLI that runs an authenticated local gateway on `127.0.0.1` in front of a CLIProxyAPI backend (`cli-proxy-api-plus`). It starts and supervises the backend, builds the backend's configuration from your settings and stored accounts, applies configuration changes while it runs, and adjusts requests on the way through (model aliases, thinking budgets, Amp CLI routes).

## Requirements

- Linux (developed on Ubuntu 22.04)
- A C++20 compiler (GCC 11 or newer) and CMake 3.16 or newer
- The libcurl and yaml-cpp development packages
- `curl`, and `python3` for the tests and for the backend check in `scripts/provision-backend.sh`

```bash
sudo apt update
sudo apt install -y build-essential cmake curl pkg-config libcurl4-openssl-dev libyaml-cpp-dev python3
```

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
./build/axproxy --version
```

## Install

```bash
./scripts/install.sh
```

This builds AxProxy in `build/`, installs `~/.local/bin/axproxy`, and installs and enables the systemd user service `axproxy.service` without starting it. Your settings in `~/.config/axproxy` are left as they are. Pass `--no-service` to skip the service.

### Backend

AxProxy does not include the backend. It uses the first of these that exists:

1. The path in `backend.executable`, if set
2. `~/.local/lib/axproxy/cli-proxy-api-plus`
3. `~/.local/lib/axproxy/backend/cli-proxy-api-plus`
4. `cli-proxy-api-plus` next to the `axproxy` binary
5. `cli-proxy-api-plus` on your `PATH`

`scripts/provision-backend.sh` installs a backend at the second location. Give it a release asset you trust (the binary, or a `.tar.gz` that contains it) together with its published SHA-256 checksum, or a binary you already have:

```bash
./scripts/provision-backend.sh --url <release-asset-url> --sha256 <checksum>
./scripts/provision-backend.sh --file /path/to/cli-proxy-api-plus
```

The script verifies the checksum, starts the backend once on a free port to check its health endpoint, and only then installs it. Add `--force` to replace an installed backend. `install.sh` accepts the same sources as `--backend-url`, `--backend-sha256` and `--backend-file`.

Which provider logins work depends on the backend build. GitHub Copilot login, for example, needs a `cli-proxy-api-plus` build that supports it.

### Start

```bash
systemctl --user start axproxy   # as a systemd user service
axproxy start                    # in the background, without systemd
axproxy start --foreground       # attached to the terminal
```

`axproxy start` returns once the proxy and the backend are ready, or prints why startup failed. Only one daemon runs at a time; a second `start` names the running one.

## Connecting clients

- Base URL: `http://127.0.0.1:8317` (OpenAI-compatible clients use `http://127.0.0.1:8317/v1`)
- API key: the output of `axproxy config get proxy.local_api_key`, generated on first start. Clients send it as `Authorization: Bearer <key>` or `x-api-key: <key>`.

Requests are routed by path:

- `/v1/...`, `/api/v1/...` and `/api/provider/...` (also `/provider/...`) go to the backend. Model aliases and thinking settings are applied to JSON `POST` bodies on the way.
- `/auth/cli-login` is redirected to ampcode.com, and every other path is forwarded to ampcode.com for the Amp CLI. The local key is never sent to ampcode.com; set `amp.api_key` to send your Amp key instead.
- With the Vercel AI Gateway enabled, requests for Claude models go to the gateway instead of the backend.

## Commands

| Command | Purpose |
| --- | --- |
| `axproxy start [--foreground]` | Start the daemon |
| `axproxy stop` | Stop the daemon and wait until it has exited |
| `axproxy status` | Show whether the daemon is running |
| `axproxy logs` | Show the daemon log |
| `axproxy health` | Check the backend's health endpoint |
| `axproxy providers` | List providers and accounts |
| `axproxy doctor` | Check the settings, the backend and the ports |
| `axproxy config [set <key> <value> \| get <key> \| unset <key>]` | List or change settings |
| `axproxy auth ...` | Manage accounts (see [Accounts](#accounts)) |
| `axproxy --version` | Show the version |

`health`, `providers` and `doctor` only read; they never change the configuration of a running daemon.

## Configuration

Settings are stored in `~/.config/axproxy/runtime.conf`. Change them with `axproxy config set`, `get` and `unset`; `axproxy config` lists them all.

The daemon applies changes by itself. It watches `runtime.conf`, `auth.db` and the base and user backend configurations, and it also reloads on `SIGHUP` (`systemctl --user reload axproxy`). A change to the backend's executable, arguments or port, or to the `host`, `tls` or `auth-dir` settings of the backend configuration, restarts the backend; requests that arrive during the restart wait for it. If a new configuration is invalid, the daemon keeps running with the last good one and logs the error (`axproxy logs`).

| Key | Default | Meaning |
| --- | --- | --- |
| `proxy.port` | `8317` | Port of the local gateway on 127.0.0.1 |
| `proxy.local_api_key` | generated | Key that clients must send |
| `proxy.strip_cache_control` | `false` | Remove `cache_control` prompt-caching markers from request bodies, for upstreams that reject them |
| `proxy.upstream_connect_timeout_ms` | `10000` | How long a request waits for its upstream to accept the connection, including during a backend restart |
| `proxy.upstream_idle_timeout_ms` | `600000` | Abort an upstream response that sends nothing for this long |
| `backend.executable` | see [Backend](#backend) | Backend binary |
| `backend.args` | empty | Extra backend arguments, separated by spaces. `--config <composed configuration>` is added unless you pass `--config` yourself. |
| `backend.port` | `8318` | Backend port on 127.0.0.1 |
| `backend.stop_grace_ms` | `5000` | Time the backend gets to exit after `SIGTERM` before it is killed |
| `backend.health.path` | `/healthz` | Backend health endpoint |
| `backend.health.timeout_ms` | `1500` | Timeout of a single health check |
| `backend.health.require_version` | `false` | Accept the backend only if its health response has the version header |
| `backend.health.version_header` | `x-cpa-version` | Header that carries the backend version |
| `daemon.startup_timeout_ms` | `15000` | Time the backend gets to pass its health check after it starts |
| `daemon.shutdown_grace_ms` | `5000` | Time running requests get to finish when the daemon stops |
| `daemon.restart_drain_ms` | `30000` | Time running requests get to finish before a backend restart |
| `config.base` | `~/.config/axproxy/base-config.yaml` | Backend configuration to start from. Optional, but a path you set must exist. |
| `config.user` | `~/.config/axproxy/config.yaml`, if present | Backend settings applied on top of the base configuration. A path you set must exist. |
| `provider.disabled_oauth` | empty | Comma-separated OAuth providers to disable |
| `provider.disabled_custom` | empty | Comma-separated custom providers to leave out |
| `thinking.max_tokens` | `32000` | Upper limit for `max_tokens` when a `-thinking-<budget>` model suffix sets a thinking budget |
| `thinking.adaptive_models` | `opus-4-6,opus-4.6,opus-4-7,opus-4.7` | Model name fragments that get adaptive thinking instead of a fixed budget |
| `model.aliases` | `ghcp-op-46=claude-opus-4.6,ghcp-son-46=claude-sonnet-4.6,ghcp-haik-45=claude-haiku-4.5` | Model names to rewrite, as comma-separated `alias=model` pairs. An empty value turns the built-in aliases off. |
| `amp.api_key` | empty | Amp key sent to ampcode.com in place of the local key |
| `vercel.enabled`, `vercel.api_key` | `false`, empty | Send Claude model requests to the Vercel AI Gateway with this key |

## Accounts

API keys for custom providers are stored in `~/.config/axproxy/auth.db`:

```bash
axproxy auth add custom-provider work                       # prompts for the key without echoing it
printf '%s' "$KEY" | axproxy auth add custom-provider work  # or reads it from stdin
axproxy auth list
axproxy auth disable custom-provider work
axproxy auth enable custom-provider work
axproxy auth next custom-provider
axproxy auth remove custom-provider work
```

A key given as a third argument still works, but `auth add` warns about it, because command lines are visible to other users in the process list.

OAuth providers (`claude`, `codex`, `github-copilot` or `copilot`, `gemini`, `qwen`, `antigravity`) sign in through the backend instead, which stores their credentials under `~/.cli-proxy-api`:

```bash
axproxy auth login github-copilot
axproxy auth login qwen you@example.com
```

The login helper can keep running in the background until you finish signing in in the browser. Its output goes to `~/.local/state/axproxy/auth-login.log`.

## Files

| Path | Contents |
| --- | --- |
| `~/.config/axproxy/runtime.conf` | Settings |
| `~/.config/axproxy/auth.db` | Stored API keys |
| `~/.config/axproxy/base-config.yaml` | Default base backend configuration (optional) |
| `~/.config/axproxy/config.yaml` | Default user backend configuration (optional) |
| `~/.config/axproxy/merged-config.yaml` | Backend configuration composed by AxProxy |
| `~/.local/state/axproxy/axproxy.log` | Daemon log |
| `~/.local/state/axproxy/axproxy.pid` | PID file, locked while the daemon runs |
| `~/.local/state/axproxy/auth-login.log` | Output of the login helper |
| `~/.local/lib/axproxy/cli-proxy-api-plus` | Backend installed by `provision-backend.sh` |
| `~/.cli-proxy-api` | OAuth credentials, managed by the backend |

## Uninstall

```bash
./scripts/uninstall.sh          # keeps settings, accounts and logs
./scripts/uninstall.sh --purge  # also deletes ~/.config/axproxy and ~/.local/state/axproxy
```

This stops AxProxy and removes the service, `~/.local/bin/axproxy` and the backend installed by `provision-backend.sh`. OAuth credentials in `~/.cli-proxy-api` are not touched.

## Development

```bash
cmake -S . -B build-debug -DCMAKE_BUILD_TYPE=Debug -DAXPROXY_WERROR=ON
cmake --build build-debug -j
ctest --test-dir build-debug --output-on-failure
```

CMake options:

- `-DAXPROXY_WERROR=ON` treats compiler warnings as errors.
- `-DENABLE_SANITIZERS=ON` builds with AddressSanitizer and UndefinedBehaviorSanitizer.
- `-DAXPROXY_VERSION=<version>` sets the version that `axproxy --version` reports.

Every test runs with its own temporary `HOME`, so the tests never touch your settings or a running daemon. `test_cli_smoke` and `test_daemon_integration` run the real `axproxy` binary; the daemon test uses `tests/fake_backend.py` in place of the backend, on free ports.

CI (`.github/workflows/ci.yml`) builds with warnings as errors and runs the tests in a Release build and in a Debug build with sanitizers, and checks the shell scripts with ShellCheck.

## Troubleshooting

- **`axproxy: command not found`**: add `~/.local/bin` to your `PATH`, or run `~/.local/bin/axproxy`.
- **The service does not start**: check `journalctl --user -u axproxy -n 200 --no-pager` and `axproxy logs`.
- **`backend port 8318 is already in use`**: a backend from an earlier run may still be running. Find it with `ss -ltnp 'sport = :8318'` and stop it, or change `backend.port`.
- **`config.base points to a missing file`**: fix the path, or run `axproxy config unset config.base` to use the default.
- **Logins or requests fail right away**: `axproxy doctor` shows which backend binary and configuration AxProxy uses. Set `backend.executable` if it picked the wrong binary.
- **401 from the gateway**: send the key from `axproxy config get proxy.local_api_key`.
- **`/v1/models` returns no models**: complete a provider login (for example `axproxy auth login github-copilot`), then check `axproxy providers`.
- **An upstream rejects `cache_control`**: run `axproxy config set proxy.strip_cache_control true`.
- **A port is taken**: change `proxy.port` or `backend.port` with `axproxy config set`.
