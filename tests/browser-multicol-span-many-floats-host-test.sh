#!/bin/sh
# Checks that a multicol container with many floats before a column-span: all
# sibling lays out identically and in linear time.
# Last line: browser-multicol-span-many-floats-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-multicol-span-many-floats-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-multicol-span-many-floats.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-multicol-span-many-floats-host-test: FAIL (build)"; exit 1; }

/usr/bin/python3 - "$work/page.html" <<'PY'
import sys
floats = '<div class="f"></div>' * 6000
html = (
    '<!DOCTYPE html><meta charset="utf-8"><style>'
    'body{margin:0}.mc{column-count:3;width:600px}'
    '.f{float:left;width:2px;height:2px}.sp{column-span:all;height:20px}'
    '</style><div class="mc">' + floats + '<div class="sp" id="s">S</div></div>'
    '<div class="mc" id="m2"><div style="float:left;width:20px;height:40px"></div><div id="b" style="height:10px"></div>'
    '<div class="f"></div><div class="sp" id="s2">S2</div></div>'
    '<script>addEventListener("load",function(){'
    'var r1=document.getElementById("s").getBoundingClientRect();'
    'var r2=document.getElementById("s2").getBoundingClientRect();'
    'var m2=document.getElementById("m2").getBoundingClientRect();'
    'console.log("MCOL "+Math.round(r1.left)+","+Math.round(r1.top)+","+Math.round(r1.width)+","+Math.round(r1.height)+'
    '" "+Math.round(r2.top-m2.top)+","+Math.round(r2.width)+","+Math.round(r2.height));'
    '});</script>'
)
with open(sys.argv[1], "w") as f:
    f.write(html)
PY

cat > "$work/server.py" <<'PY'
import http.server, socketserver, sys, os
port_path = os.path.abspath(sys.argv[2])
os.chdir(sys.argv[1])
class H(http.server.SimpleHTTPRequestHandler):
    def log_message(self, *a): pass
s = socketserver.TCPServer(("127.0.0.1", 0), H)
with open(port_path, "w") as f:
    f.write(str(s.server_address[1]))
s.serve_forever()
PY

srv_pid=""
cleanup() {
	if [ -n "$srv_pid" ]; then
		kill "$srv_pid" 2>/dev/null || true
		wait "$srv_pid" 2>/dev/null || true
	fi
}
trap cleanup EXIT INT TERM

/usr/bin/python3 "$work/server.py" "$work" "$work/port" &
srv_pid=$!
i=0
while [ ! -s "$work/port" ] && [ "$i" -lt 50 ]; do
	i=$((i + 1))
	sleep 0.1
done
[ -s "$work/port" ] || { echo "browser-multicol-span-many-floats-host-test: FAIL (server)"; exit 1; }
port=$(cat "$work/port")

timeout 60 "$browser" --run --stats --settle-ms=50 "http://127.0.0.1:${port}/page.html" > "$work/out" 2>&1
grep -o 'MCOL .*' "$work/out" > "$work/actual"
printf 'MCOL 0,43,600,20 13,600,20\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-multicol-span-many-floats-host-test: PASS"
	exit 0
fi
echo "browser-multicol-span-many-floats-host-test: FAIL"
exit 1
