#!/bin/sh
# Checks that a cross-origin module script blocked by CORS reports an error
# without crashing on the Linux host.
# Last line: browser-module-cors-console-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-module-cors-console-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-module-cors-console}
name=browser-module-cors-console-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/run.py" <<'PY'
import http.server, subprocess, sys, threading

class OriginB(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b'globalThis.RAN = 1;'
        self.send_response(200)
        self.send_header('Content-Type', 'text/javascript')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a):
        pass

srv_b = http.server.ThreadingHTTPServer(('127.0.0.1', 0), OriginB)
port_b = srv_b.server_port
threading.Thread(target=srv_b.serve_forever, daemon=True).start()

html = (
    '<!DOCTYPE html><meta charset="utf-8">'
    '<script type="module" src="http://127.0.0.1:%d/mod.js" '
    'onerror="console.log(\'MOD_ERR\')" onload="console.log(\'MOD_OK\')"></script>'
    '<script>window.addEventListener("load", function(){ setTimeout(function(){ console.log("DONE:" + (globalThis.RAN || 0)); }, 100); });</script>'
) % port_b

class OriginA(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = html.encode('utf-8')
        self.send_response(200)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)
    def log_message(self, *a):
        pass

srv_a = http.server.ThreadingHTTPServer(('127.0.0.1', 0), OriginA)
port_a = srv_a.server_port
threading.Thread(target=srv_a.serve_forever, daemon=True).start()

r = subprocess.run(
    [sys.argv[1], '--run', '--async', '--settle-ms=3000', 'http://127.0.0.1:%d/' % port_a],
    capture_output=True, text=True, errors='replace', timeout=30
)
out = r.stdout + r.stderr
if r.returncode != 0 or 'MOD_ERR' not in out or 'DONE:0' not in out or 'Access-Control-Allow-Origin' not in out:
    print(out)
    sys.exit(1)
PY

if /usr/bin/python3 -I "$work/run.py" "$browser"; then
	echo "$name: PASS"
	exit 0
else
	echo "$name: FAIL"
	exit 1
fi
