#!/bin/sh
# Checks that percentage min-height, max-height, and min-width limits apply to
# replaced grid items (img, canvas, svg) and preserve their aspect ratios.
# Last line: browser-grid-replaced-percent-limits-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-replaced-percent-limits-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-grid-replaced-percent-limits.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-grid-replaced-percent-limits-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-replaced-percent-limits</title>
<style>
body{margin:0}
.g1{display:grid;grid-template-columns:200px;grid-template-rows:1fr;height:100px}
.g1s{display:grid;grid-template-columns:200px;grid-template-rows:1fr;height:100px;justify-items:stretch}
.g2{display:grid;grid-template-columns:200px;grid-template-rows:auto;height:100px}
.g3{display:grid;grid-template-columns:1fr;grid-template-rows:100px;width:200px}
</style>
<div class="g1"><img id="i1" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='40' height='20'></svg>" style="min-height:80%"></div>
<div class="g1"><canvas id="c1" width="40" height="20" style="min-height:80%"></canvas></div>
<div class="g1"><svg id="s1" width="40" height="20" viewBox="0 0 40 20" style="min-height:80%"></svg></div>
<div class="g1"><svg id="s2" viewBox="0 0 40 20" style="min-height:80%"></svg></div>
<div class="g1"><img id="i2" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='80' height='60'></svg>" style="max-height:30%"></div>
<div class="g1"><canvas id="c2" width="80" height="60" style="max-height:30%"></canvas></div>
<div class="g1"><img id="is1" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='80' height='60'></svg>" style="max-height:30%;justify-self:stretch"></div>
<div class="g1s"><img id="is2" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='80' height='60'></svg>" style="max-height:30%"></div>
<div class="g1"><canvas id="cs1" width="80" height="60" style="max-height:30%;justify-self:stretch"></canvas></div>
<div class="g1s"><svg id="ss1" viewBox="0 0 80 60" style="max-height:30%"></svg></div>
<div class="g1"><iframe id="f1" style="max-height:30%"></iframe></div>
<div class="g1"><iframe id="f2" style="max-height:30%;aspect-ratio:1/1"></iframe></div>
<div class="g1s"><iframe id="f3" style="max-height:30%"></iframe></div>
<div class="g2"><img id="i3" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='40' height='20'></svg>" style="min-height:80%"></div>
<div class="g2"><img id="i4" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='80' height='60'></svg>" style="max-height:30%"></div>
<div class="g3"><img id="i5" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='40' height='20'></svg>" style="min-width:80%"></div>
<div class="g3"><canvas id="c5" width="40" height="20" style="min-width:80%"></canvas></div>
<script>
addEventListener("load", function () {
	var ids = ["i1","c1","s1","s2","i2","c2","is1","is2","cs1","ss1","f1","f2","f3","i3","i4","i5","c5"];
	var parts = [];
	for (var i = 0; i < ids.length; i++) {
		var r = document.getElementById(ids[i]).getBoundingClientRect();
		parts.push(ids[i] + "=" + Math.round(r.width) + "x" + Math.round(r.height));
	}
	console.log("GRL " + parts.join(" "));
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
[ -s "$work/port" ] || { echo "browser-grid-replaced-percent-limits-host-test: FAIL (server)"; exit 1; }
port=$(cat "$work/port")

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=600 "http://127.0.0.1:${port}/page.html" > "$work/out" 2>&1
grep -o 'GRL .*' "$work/out" > "$work/actual"
printf 'GRL i1=160x80 c1=160x80 s1=40x80 s2=200x100 i2=40x30 c2=40x30 is1=200x45 is2=200x45 cs1=200x45 ss1=200x30 f1=304x50 f2=50x50 f3=200x35 i3=160x80 i4=40x30 i5=160x80 c5=160x80\n' > "$work/expected"
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-replaced-percent-limits-host-test: PASS"
	exit 0
fi
echo "browser-grid-replaced-percent-limits-host-test: FAIL"
exit 1
