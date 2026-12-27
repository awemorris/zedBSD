#!/bin/sh
# Verifies that Content-Security-Policy font-src blocks disallowed web fonts
# (including cross-origin 302 redirects in both async and sync modes without
# hitting the blocked origin) and allows permitted ones.
# Last line: browser-font-csp-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-font-csp-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
font_file="$root/userland/desktop/fonts/mahora/Mahora-Mono.ttf"
name=browser-font-csp-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
[ -r "$font_file" ] || { echo "$name: FAIL (font)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-font-csp.XXXXXX") || exit 1
fi

cat > "$work/server.py" <<'PY'
import http.server, json, sys, threading

font_path = sys.argv[1]
port_file = sys.argv[2]
log_file = sys.argv[3]
with open(font_path, 'rb') as fh:
    font_bytes = fh.read()
hits = {'blocked': 0, 'allowed': 0, 'redir_target': 0}
port_b = [0]

class HandlerB(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        hits['redir_target'] += 1
        with open(log_file, 'w') as lf:
            json.dump(hits, lf)
        self.send_response(200)
        self.send_header('Content-Type', 'font/ttf')
        self.send_header('Access-Control-Allow-Origin', '*')
        self.send_header('Content-Length', str(len(font_bytes)))
        self.end_headers()
        self.wfile.write(font_bytes)

class HandlerA(http.server.BaseHTTPRequestHandler):
    def log_message(self, fmt, *args):
        pass
    def do_GET(self):
        if self.path == '/blocked.html':
            body = (
                '<!doctype html><meta charset="utf-8">'
                '<meta http-equiv="Content-Security-Policy" content="font-src \'none\'">'
                '<body><script>'
                'var spv = "";'
                'document.addEventListener("securitypolicyviolation", function(e) { spv = e.violatedDirective; });'
                'var ff = new FontFace("BlockedFace", "url(/blocked.ttf)");'
                'document.fonts.add(ff);'
                'ff.load().then(function() { console.log("BLOCKED_RES loaded spv=" + spv); }, '
                'function() { console.log("BLOCKED_RES rejected spv=" + spv); });'
                '</script></body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/allowed.html':
            body = (
                '<!doctype html><meta charset="utf-8">'
                '<meta http-equiv="Content-Security-Policy" content="font-src \'self\'">'
                '<body><script>'
                'var spv = 0;'
                'document.addEventListener("securitypolicyviolation", function() { spv++; });'
                'var ff = new FontFace("AllowedFace", "url(/allowed.ttf)");'
                'document.fonts.add(ff);'
                'ff.load().then(function() { console.log("ALLOWED_RES loaded status=" + ff.status + " spv=" + spv); }, '
                'function() { console.log("ALLOWED_RES rejected spv=" + spv); });'
                '</script></body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/redir.html':
            body = (
                '<!doctype html><meta charset="utf-8">'
                '<meta http-equiv="Content-Security-Policy" content="font-src \'self\'">'
                '<body><script>'
                'var spv = "";'
                'document.addEventListener("securitypolicyviolation", function(e) { spv = e.violatedDirective; });'
                'var ff = new FontFace("RedirFace", "url(/redir.ttf)");'
                'document.fonts.add(ff);'
                'ff.load().then(function() { console.log("REDIR_RES loaded spv=" + spv); }, '
                'function() { console.log("REDIR_RES rejected spv=" + spv); });'
                '</script></body>'
            ).encode('utf-8')
            self.send_response(200)
            self.send_header('Content-Type', 'text/html; charset=utf-8')
            self.send_header('Content-Length', str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif self.path == '/redir.ttf':
            self.send_response(302)
            self.send_header('Location', 'http://127.0.0.1:' + str(port_b[0]) + '/target.ttf')
            self.send_header('Content-Length', '0')
            self.end_headers()
        elif self.path == '/blocked.ttf':
            hits['blocked'] += 1
            with open(log_file, 'w') as lf:
                json.dump(hits, lf)
            self.send_response(200)
            self.send_header('Content-Type', 'font/ttf')
            self.send_header('Content-Length', str(len(font_bytes)))
            self.end_headers()
            self.wfile.write(font_bytes)
        elif self.path == '/allowed.ttf':
            hits['allowed'] += 1
            with open(log_file, 'w') as lf:
                json.dump(hits, lf)
            self.send_response(200)
            self.send_header('Content-Type', 'font/ttf')
            self.send_header('Content-Length', str(len(font_bytes)))
            self.end_headers()
            self.wfile.write(font_bytes)
        else:
            self.send_response(404)
            self.end_headers()

with open(log_file, 'w') as lf:
    json.dump(hits, lf)
srv_b = http.server.HTTPServer(('127.0.0.1', 0), HandlerB)
port_b[0] = srv_b.server_address[1]
srv_a = http.server.HTTPServer(('127.0.0.1', 0), HandlerA)
threading.Thread(target=srv_b.serve_forever, daemon=True).start()
with open(port_file, 'w') as pf:
    pf.write(str(srv_a.server_address[1]))
srv_a.serve_forever()
PY

port_file="$work/port"
log_file="$work/hits.json"
if [ -x /usr/bin/python3 ]; then py=/usr/bin/python3; else py=python3; fi
"$py" "$work/server.py" "$font_file" "$port_file" "$log_file" &
srv_pid=$!
trap 'kill "$srv_pid" 2>/dev/null || true; wait "$srv_pid" 2>/dev/null || true' EXIT INT TERM

i=0
while [ ! -s "$port_file" ] && [ "$i" -lt 100 ]; do
	sleep 0.1
	i=$((i + 1))
done
[ -s "$port_file" ] || { echo "$name: FAIL (server)"; exit 1; }
port=$(cat "$port_file")

out1="$work/blocked.out"
out2="$work/allowed.out"
out3="$work/redir-async.out"
out4="$work/redir-sync.out"
timeout 60 "$browser" --run --async --settle-ms=500 "http://127.0.0.1:$port/blocked.html" > "$out1" 2>&1 || {
	echo "$name: FAIL (blocked run)"
	exit 1
}
timeout 60 "$browser" --run --async --settle-ms=500 "http://127.0.0.1:$port/allowed.html" > "$out2" 2>&1 || {
	echo "$name: FAIL (allowed run)"
	exit 1
}
timeout 60 "$browser" --run --async --settle-ms=500 "http://127.0.0.1:$port/redir.html" > "$out3" 2>&1 || {
	echo "$name: FAIL (redir async run)"
	exit 1
}
timeout 60 "$browser" --run --settle-ms=500 "http://127.0.0.1:$port/redir.html" > "$out4" 2>&1 || {
	echo "$name: FAIL (redir sync run)"
	exit 1
}

l1=$(grep -m1 '^BLOCKED_RES ' "$out1" || true)
l2=$(grep -m1 '^ALLOWED_RES ' "$out2" || true)
l3=$(grep -m1 '^REDIR_RES ' "$out3" || true)
l4=$(grep -m1 '^REDIR_RES ' "$out4" || true)
hits=$(cat "$log_file")
echo "blocked: $l1 | allowed: $l2 | redir-async: $l3 | redir-sync: $l4 | hits=$hits"

case "$l1" in
	"BLOCKED_RES rejected spv=font-src") ;;
	*) echo "$name: FAIL (blocked)"; exit 1 ;;
esac
case "$l2" in
	"ALLOWED_RES loaded status=loaded spv=0") ;;
	*) echo "$name: FAIL (allowed)"; exit 1 ;;
esac
case "$l3" in
	"REDIR_RES rejected spv=font-src") ;;
	*) echo "$name: FAIL (redir-async)"; exit 1 ;;
esac
case "$l4" in
	"REDIR_RES rejected spv=font-src") ;;
	*) echo "$name: FAIL (redir-sync)"; exit 1 ;;
esac
case "$hits" in
	*'"blocked": 0'*'"allowed": 1'*'"redir_target": 0'*) echo "$name: PASS"; exit 0 ;;
	*) echo "$name: FAIL (hits)"; exit 1 ;;
esac
