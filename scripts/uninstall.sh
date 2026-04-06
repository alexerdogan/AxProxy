#!/usr/bin/env bash
set -euo pipefail

systemctl --user stop axproxy.service || true
systemctl --user disable axproxy.service || true
rm -f "${HOME}/.config/systemd/user/axproxy.service"
systemctl --user daemon-reload
rm -f "${HOME}/.local/bin/axproxy"
rm -f "${HOME}/.local/lib/axproxy/cli-proxy-api-plus"

echo "Uninstalled axproxy"
