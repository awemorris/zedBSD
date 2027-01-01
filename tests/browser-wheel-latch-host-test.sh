#!/bin/sh
# Checks that turns of the wheel that go on move the scroller the first of them moved, and nothing around it or in it, also at
# its end, until a pause or the pointer's move ends them (page/input.c, page->wheel_latch): an element, one in another, the page,
# and a frame of the same and of another site.  The values are Chromium's.  On the Linux host, no other site.
# Last line: browser-wheel-latch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-wheel-latch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-wheel-latch}
name=browser-wheel-latch-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/pages" || exit 1
failed=0

# The page: A (300x200, 450 to scroll) and, with nest, B in it (200x150, 350 to scroll), at 50,300; a frame at 400,300.
cat > "$work/pages/wheel.html" <<'PAGE'
<!doctype html><meta charset=utf-8><style>
body { margin: 0; height: 3000px }
#a { position: absolute; left: 50px; top: 300px; width: 300px; height: 200px; overflow: auto }
#b { width: 200px; height: 150px }
.nest #b { overflow: auto }
#a > p, #b > p { margin: 0; height: 500px }
iframe { position: absolute; left: 400px; top: 300px; width: 300px; height: 200px; border: 0 }
</style><div id=a><div id=b><p>b</p></div><p>a</p></div>
<script>
const q = new URLSearchParams(location.search), a = document.getElementById('a'), b = document.getElementById('b');
let turns = 0, seen = 0;
if (q.has('nest')) document.body.className = 'nest';
if (q.has('frame')) {
	const frame = document.createElement('iframe');
	frame.src = (q.get('frame') === 'other' ? 'http://localhost:' + location.port : '') + '/frame.html';
	document.body.append(frame);
}
if (q.has('page')) scrollTo(0, +q.get('page'));
if (q.has('a')) a.scrollTop = +q.get('a');
addEventListener('message', event => { seen = event.data; });
addEventListener('wheel', () => {
	turns++;
	if (turns === +q.get('gone')) a.style.display = 'none';
	/* A task as long as a pause between two turns. */
	if (turns === +q.get('pause')) setTimeout(() => { const from = Date.now(); while (Date.now() - from < 700) ; }, 0);
});
addEventListener('keydown', () => {
	console.log('AT page=' + Math.round(scrollY) + ' a=' + Math.round(a.scrollTop) + ' b=' + Math.round(b.scrollTop) + ' frame=' + seen);
});
</script>
PAGE
cat > "$work/pages/frame.html" <<'PAGE'
<!doctype html><meta charset=utf-8><style>body { margin: 0; height: 500px }</style>
<script>addEventListener('scroll', () => parent.postMessage(Math.round(scrollY), '*'));</script>frame
PAGE

# The server, on a port of the system's choice (the page's site is 127.0.0.1, the other one localhost).
: > "$work/port"
/usr/bin/python3 -I - "$work/pages" > "$work/port" 2> "$work/server.log" <<'PY' &
import functools, http.server, sys

handler = functools.partial(http.server.SimpleHTTPRequestHandler, directory=sys.argv[1])
server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), handler)
print(server.server_port, flush=True)
server.serve_forever()
PY
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 100 ]; do
	sleep 0.1
	tries=$((tries + 1))
done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

# try NAME QUERY WANT ARGUMENT...: the places after the arguments' turns, with the view's own threads or (mode empty) without.
mode=--threads
try() {
	label=$1
	query=$2
	want=$3
	shift 3
	timeout 60 "$browser" --run $mode --settle-ms=3000 --width=800 --height=700 "$@" --key=q "http://127.0.0.1:$port/wheel.html?$query" \
	    > "$work/$label.log" 2>&1
	got=$(sed -n 's/.*AT \(page=.*\)/\1/p' "$work/$label.log" | tail -n 1)
	if [ "$got" = "$want" ]; then
		echo "PASS $label"
	else
		echo "FAIL $label: $got, not $want"
		failed=1
	fi
}

try end '' 'page=0 a=450 b=0 frame=0' --wheel=150,400,200,200,200,120,120
try back 'nest' 'page=0 a=0 b=230 frame=0' --wheel=100,350,120,120,120,120,120,-120
try page 'a=450&page=100' 'page=0 a=450 b=0 frame=0' --wheel=150,300,120,-120,-120
try nowhere '' 'page=0 a=240 b=0 frame=0' --wheel=150,400,-120,120,120
try gone 'gone=3' 'page=0 a=0 b=0 frame=0' --wheel=150,400,120,120,120,120
try pause 'pause=3' 'page=120 a=450 b=0 frame=0' --wheel=150,400,200,200,200,120
try frame 'frame=same' 'page=0 a=0 b=0 frame=300' --wheel=500,400,200,200,200,120,120
try other 'frame=other' 'page=0 a=0 b=0 frame=300' --wheel=500,400,200,200,200,120,120
try other-far 'frame=other' 'page=120 a=0 b=0 frame=300' --wheel=500,400,200,200,200 --wheel=520,402,120

# The pointer between two turns; each --wheel waits for the page to rest, which takes no time on the clock of a view without threads.
mode=
try near '' 'page=0 a=450 b=0 frame=0' --wheel=150,400,200,200,200 --wheel=155,402,120
try far '' 'page=120 a=450 b=0 frame=0' --wheel=150,400,200,200,200 --wheel=170,402,120

if [ "$failed" -ne 0 ]; then
	echo "$name: FAIL"
	exit 1
fi
echo "$name: PASS"
