#!/usr/bin/env python3
"""Stand-in for cli-proxy-api-plus in tests.

Reads the listen port from the YAML file passed with --config, answers the
health check with a version header, and echoes every other request as JSON,
including its own pid and port so tests can tell backend instances apart.
Like the real backend, it appends a server id to its config file on startup.
While $HOME/fake-backend-ignore-term exists, SIGTERM is ignored.
"""
import json
import os
import re
import signal
import sys
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer


def config_path(args):
    for i, arg in enumerate(args):
        if arg in ("--config", "-config") and i + 1 < len(args):
            return args[i + 1]
        for prefix in ("--config=", "-config="):
            if arg.startswith(prefix):
                return arg[len(prefix):]
    sys.exit("fake backend: no --config argument")


def listen_port(path):
    with open(path, encoding="utf-8") as config:
        match = re.search(r"^port:\s*['\"]?(\d+)", config.read(), re.MULTILINE)
    if not match:
        sys.exit(f"fake backend: no port in {path}")
    return int(match.group(1))


def record_server_id(path):
    with open(path, encoding="utf-8") as config:
        text = config.read()
    if re.search(r"^\s+server-id:", text, re.MULTILINE):
        return
    with open(path, "a", encoding="utf-8") as config:
        if text and not text.endswith("\n"):
            config.write("\n")
        config.write(f"server:\n  server-id: {uuid.uuid4()}\n")


def on_sigterm(_signum, _frame):
    if os.path.exists(os.path.join(os.environ.get("HOME", ""), "fake-backend-ignore-term")):
        return
    os._exit(0)


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def log_message(self, *_args):
        pass

    def reply(self, status, payload, extra_headers=()):
        body = json.dumps(payload).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        for name, value in extra_headers:
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)
        self.close_connection = True

    def echo(self):
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b""
        try:
            body = json.loads(raw) if raw else None
        except ValueError:
            body = raw.decode(errors="replace")
        self.reply(200, {
            "pid": os.getpid(),
            "port": self.server.server_address[1],
            "method": self.command,
            "path": self.path,
            "authorization": self.headers.get("Authorization"),
            "body": body,
        })

    def do_GET(self):
        if self.path == "/healthz":
            self.reply(200, {"status": "ok"}, [("X-CPA-VERSION", "fake-1.0")])
        else:
            self.echo()

    def do_POST(self):
        self.echo()


def main():
    signal.signal(signal.SIGTERM, on_sigterm)
    path = config_path(sys.argv[1:])
    port = listen_port(path)
    record_server_id(path)
    server = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    server.daemon_threads = True
    print(f"fake backend pid {os.getpid()} listening on 127.0.0.1:{port}", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
