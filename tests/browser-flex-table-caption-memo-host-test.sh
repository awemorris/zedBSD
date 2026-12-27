#!/bin/sh
# Checks that stretching a flex item table with a caption and max-height does
# not skip layout with a mismatched memoized height under memo verification.
# Last line: browser-flex-table-caption-memo-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-table-caption-memo-host-test.sh [WORK_DIR]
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
	work=$(mktemp -d "$root/build/tmp/browser-flex-table-caption-memo.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "browser-flex-table-caption-memo-host-test: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>flex-table-caption-memo</title>
<style>
body{margin:0;font:16px/20px sans-serif}
.f{display:flex;height:150px;width:300px}
table{max-height:70px;border-spacing:2px}
caption{margin:7px}
td{height:22px}
</style>
<div id="host"></div>
<script>
addEventListener("load", function () {
	var host = document.getElementById("host");
	for (var i = 0; i < 2; i++) {
		host.innerHTML = '<div class="f"><table id="t"><caption>c</caption><tr><td>a</td></tr><tr><td>b</td></tr></table><div>p</div></div>';
		var r = document.getElementById("t").getBoundingClientRect();
		if (i === 1)
			console.log("MEMO_OK " + Math.round(r.height));
	}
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
[ -s "$work/port" ] || { echo "browser-flex-table-caption-memo-host-test: FAIL (server)"; exit 1; }
port=$(cat "$work/port")

BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=400 "http://127.0.0.1:${port}/page.html" > "$work/out" 2>&1
rc=$?
if [ "$rc" -ne 0 ] || grep -q 'layout memo:' "$work/out"; then
	grep 'layout memo:' "$work/out" || true
	echo "browser-flex-table-caption-memo-host-test: FAIL (memo)"
	exit 1
fi
if grep -q 'MEMO_OK ' "$work/out"; then
	echo "browser-flex-table-caption-memo-host-test: PASS"
	exit 0
fi
echo "browser-flex-table-caption-memo-host-test: FAIL"
exit 1
