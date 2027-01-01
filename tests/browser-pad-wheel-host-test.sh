#!/bin/sh
# Checks what a page hears of a touch pad's scroll gesture (view/view.c, view/remote.c): its first move is a wheel event the
# page may stop; where it does not, the scroller under the place follows the moves and the page only hears of them; where it
# does, or where nothing scrolls, every move is a turn of the wheel.  A finger's gesture on the screen makes no wheel event.
# Last line: browser-pad-wheel-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-pad-wheel-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-pad-wheel}
name=browser-pad-wheel-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/pages" || exit 1
failed=0
server=

# Stops the web server this script started (only its own process).
cleanup() {
	if [ -n "$server" ]; then
		kill "$server" 2>/dev/null
		wait "$server" 2>/dev/null
	fi
}
trap cleanup EXIT

# The server, on a port of the system's choice (a port a run before left is taken away first).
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
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

# What every page logs: each wheel event (its distance, and whether it can be stopped), and where things are as q is pressed.
cat > "$work/pages/log.js" <<'JS'
function wheel(e) {
	parent.postMessage('WHEEL ' + e.deltaY + (e.cancelable ? ' may' : ' told'), '*');
	if (stop)
		e.preventDefault();
}
addEventListener('message', function (e) {
	if (e.data === 'where') {
		parent.postMessage('FRAME ' + scrollY + ' ' + (document.getElementById('s') || {}).scrollTop, '*');
	} else {
		console.log(e.data);
	}
});
addEventListener('keyup', function () {
	var f = document.querySelector('iframe');
	console.log('AT ' + scrollY + ' ' + (document.getElementById('s') || {}).scrollTop);
	if (f)
		f.contentWindow.postMessage('where', '*');
});
addEventListener('load', function () {
	document.getElementById('on').addEventListener('wheel', wheel, { passive: false });
});
JS

# Makes a page (or a frame) of a name, whether its listener stops the wheel, a height and a body.
page() {
	cat > "$work/pages/$1.html" <<HTML
<!DOCTYPE html><meta charset="utf-8"><style>body { margin: 0; height: $3 } #s, #on, iframe { width: 200px; height: 200px; border: 0 }
#s { overflow: auto } .t { height: 600px }</style>$4<script>var stop = $2;</script><script src="log.js"></script>
HTML
}

# Runs a page with a gesture of moves of 10, 20 and 30 and compares what it logged (with a fourth word, only in a view of its own threads).
check() {
	for mode in '' --threads; do
		[ -z "$mode" ] && [ -n "${4:-}" ] && continue
		timeout 60 "$browser" --run $mode --settle-ms=300 --width=480 --height=600 "$2=40,30,10,20,30" --key=q \
		    "http://127.0.0.1:$port/$1.html" > "$work/$1.log" 2>&1
		sed -n '/^WHEEL \|^AT \|^FRAME /p' "$work/$1.log" > "$work/$1.out"
		printf '%s\n' "$3" > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1 $2 $mode"; else echo "FAIL $1 $2 $mode"; failed=1; fi
	done
}

inner='<div id="on"><div id="s"><div class="t"></div></div></div>'
plain='<div id="on"></div>'

# A scroller whose page lets it scroll: the first move may be stopped, and the page hears of the rest.
page inner false 3000px "$inner"
check inner --pad "WHEEL 10 may
WHEEL 20 told
WHEEL 30 told
AT 0 60"

# A finger on the screen moves it too, and there is no wheel.
check inner --drag "AT 0 60"

# A page that stops the wheel (a map's) keeps its scroller, and itself, where they are.
page inner-stopped true 3000px "$inner"
check inner-stopped --pad "WHEEL 10 may
WHEEL 20 may
WHEEL 30 may
AT 0 0"
page stopped true 3000px "$plain"
check stopped --pad "WHEEL 10 may
WHEEL 20 may
WHEEL 30 may
AT 0 undefined"

# The page's own scroll is the program's to place: the view tells the page of its moves and scrolls nothing.
page own false 3000px "$plain"
check own --pad "WHEEL 10 may
WHEEL 20 told
WHEEL 30 told
AT 0 undefined"

# Where nothing scrolls, the page still has every turn.
page nowhere false 100px "$plain"
check nowhere --pad "WHEEL 10 may
WHEEL 20 may
WHEEL 30 may
AT 0 undefined"

# The same in a frame of another site (shown by a view of its own threads).
frame() {
	page "$1-in" "$2" "$3" "$4"
	page "$1" false 100px "<iframe src=\"http://localhost:$port/$1-in.html\"></iframe><div id=\"on\"></div>"
}
frame frame-inner false 100px "$inner"
check frame-inner --pad "WHEEL 10 may
WHEEL 20 told
WHEEL 30 told
AT 0 undefined
FRAME 0 60" threads
frame frame-stopped true 3000px "$inner"
check frame-stopped --pad "WHEEL 10 may
WHEEL 20 may
WHEEL 30 may
AT 0 undefined
FRAME 0 0" threads
frame frame-nowhere false 100px "$plain"
check frame-nowhere --pad "WHEEL 10 may
WHEEL 20 may
WHEEL 30 may
AT 0 undefined
FRAME 0 undefined" threads

if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
