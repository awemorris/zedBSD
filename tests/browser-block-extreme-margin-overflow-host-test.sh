#!/bin/sh
# Checks that extreme margins and heights on block children saturate within the
# 32-bit layout coordinate range instead of wrapping around signed integers.
# Last line: browser-block-extreme-margin-overflow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-block-extreme-margin-overflow-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-block-extreme-margin-overflow.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-block-extreme-margin-overflow-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>block-extreme-margin</title>
<style>
body{margin:0}
.wrap{width:200px}
</style>
<div id="w1" class="wrap">
  <div style="height:20000000px">a</div>
  <div style="height:20000000px">b</div>
</div>
<div id="w2" class="wrap">
  <div style="margin-left:30000000px;margin-right:30000000px;width:100px;height:10px">c</div>
</div>
<div id="w3" class="wrap">
  <div style="height:10px;margin-bottom:30000000px">d</div>
  <div style="height:30000000px">e</div>
</div>
<script>
addEventListener("load", function () {
	var h1 = document.getElementById("w1").offsetHeight;
	var h2 = document.getElementById("w2").offsetHeight;
	var h3 = document.getElementById("w3").offsetHeight;
	console.log("BOVF " + (h1 > 10000000 ? "ok" : "bad:" + h1) + " " +
	    (h2 === 10 ? "ok" : "bad:" + h2) + " " +
	    (h3 > 10000000 ? "ok" : "bad:" + h3));
});
</script>
PAGE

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
[ -s "$work/port" ] || { echo "browser-block-extreme-margin-overflow-host-test: FAIL (server)"; exit 1; }
port=$(cat "$work/port")

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=400 "http://127.0.0.1:${port}/page.html" > "$work/out" 2>&1
if grep -q 'layout/block\.c:.*runtime error:' "$work/out"; then
	grep -E 'layout/block\.c:.*runtime error:' "$work/out"
	echo "browser-block-extreme-margin-overflow-host-test: FAIL (ubsan)"
	exit 1
fi
grep -o 'BOVF .*' "$work/out" > "$work/actual"
printf 'BOVF ok ok ok\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-block-extreme-margin-overflow-host-test: PASS"
	exit 0
fi
echo "browser-block-extreme-margin-overflow-host-test: FAIL"
exit 1
