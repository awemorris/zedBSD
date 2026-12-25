#!/bin/sh
# Checks the viewport of an iframe of another site (paint/list.c,
# page_paint_reframe of page/page.c, view/remote.c) on the Linux host: the
# page around it is painted again and again without being laid out, and the
# frame's document must keep the size the page laid the iframe out at.
# Last line: browser-frame-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-frame-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-frame-size}
[ -x "$browser" ] || { echo "browser-frame-size-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work/pages" || exit 1
server=

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The page: a box whose color changes, and the iframe of another site (localhost is not the site of 127.0.0.1).
cat > "$work/pages/parent.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>parent</title>
<div id="turn" style="width:60px;height:20px;background:#c00"></div>
<iframe id="frame" width="300" height="200" style="border:0"></iframe>
<script>
document.getElementById('frame').src = location.origin.replace('127.0.0.1', 'localhost') + '/child.html';
var turns = 0;
setInterval(function () {
	turns++;
	document.getElementById('turn').style.background = turns % 2 ? '#0c0' : '#c00';
}, 100);
</script>
PAGE

# The frame's document: each size it is given, and the last one.
cat > "$work/pages/child.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>child</title><body style="margin:0">child
<script>
addEventListener('resize', function () { console.log('SIZE ' + innerWidth + 'x' + innerHeight); });
setTimeout(function () { console.log('LAST ' + innerWidth + 'x' + innerHeight); }, 1500);
</script>
PAGE

# The server, on a port of the system's choice.
: > "$work/port"
/usr/bin/python3 -I - "$work/pages" > "$work/port" 2> "$work/server.log" <<'PY' &
import functools, http.server, sys

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
print(server.server_address[1], flush=True)
server.serve_forever()
PY
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "browser-frame-size-host-test: FAIL (server)"; exit 1; }

# The sizes the frame's document was given: only the iframe's, which it has at the end.
timeout 60 "$browser" --run --threads --settle-ms=2500 --width=500 --height=400 "http://127.0.0.1:$port/parent.html" > "$work/out" 2>&1
last=$(grep -c 'LAST 300x200' "$work/out")
other=$(grep 'SIZE ' "$work/out" | grep -vc 'SIZE 300x200')
echo "at the end 300x200: $last (1 expected); other sizes on the way: $other (0 expected)"
if [ "$last" -eq 1 ] && [ "$other" -eq 0 ]; then
	echo "browser-frame-size-host-test: PASS"
	exit 0
fi
echo "browser-frame-size-host-test: FAIL"
exit 1
