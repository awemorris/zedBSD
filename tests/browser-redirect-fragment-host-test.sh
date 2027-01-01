#!/bin/sh
# Checks that the fragment of a URL goes with a request through its redirects when a Location gives none, and that a
# Location's own (also an empty one) takes its place: of a page (fetched at once, in the background and on threads of its
# own) and of an iframe, for each status, over one hop and two and to another origin; that the server is never sent a
# fragment; that the element it names is scrolled to; and that the URL of a fetch's and an XMLHttpRequest's response has
# none.  Uses a local server on two ports.
# Last line: browser-redirect-fragment-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-redirect-fragment-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-redirect-fragment}
name=browser-redirect-fragment-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# /go/STATUS/KIND is a redirect: KIND none and own to /page without and with a fragment, empty to an empty one, twice to
# another redirect, away to the other port.
cat > "$work/server.py" <<'PY'
import http.server, sys, threading

PAGE = b"""<!DOCTYPE html><meta charset="utf-8"><title>page</title><body><p style="height:3000px">top</p>
<p id="one">one</p><p style="height:3000px">middle</p><p id="two">two</p><p style="height:3000px">end</p><script>
onload = function () {
	var target = document.querySelector(':target');
	var text = location.pathname + ' [' + location.hash + '] ' + (/#/.test(location.href) ? 'with' : 'without') + ' at ' + (target ? target.id : 'none');
	if (parent !== self) parent.postMessage(text, '*');
	else setTimeout(function () { console.log(text + ' ' + (scrollY > 0 ? 'down' : 'top')); }, 50);
};
</script>"""
FRAMES = b"""<!DOCTYPE html><meta charset="utf-8"><title>frames</title><body><script>
var list = ['301/none', '302/none', '303/none', '307/none', '308/none', '302/own', '302/empty', '302/twice', '302/away'], at = 0;
var frame = document.createElement('iframe');
onmessage = function (e) { console.log(list[at] + ' ' + e.data); at++; next(); };
function next() {
	if (at < list.length) { frame.src = '/go/' + list[at] + '#one'; if (!frame.parentNode) document.body.appendChild(frame); return; }
	fetch('/go/302/none#one').then(function (r) { console.log('fetch none ' + new URL(r.url).pathname + ' ' + /#/.test(r.url)); return fetch('/go/302/own#one'); })
	.then(function (r) { console.log('fetch own ' + new URL(r.url).pathname + ' ' + /#/.test(r.url)); return fetch('/page#one'); })
	.then(function (r) {
		console.log('fetch plain ' + new URL(r.url).pathname + ' ' + /#/.test(r.url) + ' ' + r.redirected);
		var x = new XMLHttpRequest();
		x.open('GET', '/go/302/none#one');
		x.onload = function () { console.log('xhr ' + new URL(x.responseURL).pathname + ' ' + /#/.test(x.responseURL)); console.log('end'); };
		x.send();
	});
}
next();
</script>"""

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        parts, body, status = self.path.split('/'), PAGE, 200
        if '#' in self.path:
            print('sent', self.path, flush=True)
        if self.path == '/frames':
            body = FRAMES
        if parts[1] == 'go':
            status, body = int(parts[2]), b''
        self.send_response(status)
        if status != 200:
            self.send_header('Location', {'none': '/page', 'own': '/page#two', 'empty': '/page#', 'twice': '/go/307/none',
                                          'away': 'http://127.0.0.1:%d/page' % second.server_port}[parts[3]])
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass

first = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
second = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=second.serve_forever, daemon=True).start()
with open(sys.argv[1], 'w') as out:
    out.write('%d\n' % first.server_port)
first.serve_forever()
PY

# The server, stopped however the test ends.
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT
trap 'exit 1' HUP INT TERM
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do tries=$((tries + 1)); sleep 0.1; done
port=$(cat "$work/port")
[ -n "$port" ] || { echo "$name: FAIL (server)"; exit 1; }

# Loads a URL in one way of fetching, and compares what the page says with the lines expected (parted by commas).
failed=0
check() {
	timeout 60 "$browser" --run $2 --settle-ms="$4" --width=480 --height=360 "http://127.0.0.1:$port/$3" > "$work/$1.out" 2>&1 ||
		{ echo "FAIL $1 (exit)"; failed=1; }
	printf '%s\n' "$5" | tr ',' '\n' > "$work/$1.expected"
	if diff "$work/$1.expected" "$work/$1.out"; then echo "PASS $1"; else echo "FAIL $1"; failed=1; fi
}
for mode in "" --async --threads; do
	for status in 301 302 303 307 308; do
		check "page$mode-$status" "$mode" "go/$status/none#one" 500 '/page [#one] with at one down'
	done
	check "page$mode-own" "$mode" 'go/302/own#one' 500 '/page [#two] with at two down'
	check "page$mode-empty" "$mode" 'go/302/empty#one' 500 '/page [] with at none top'
	check "page$mode-twice" "$mode" 'go/302/twice#one' 500 '/page [#one] with at one down'
	check "page$mode-away" "$mode" 'go/302/away#one' 500 '/page [#one] with at one down'
	check "page$mode-plain" "$mode" 'go/302/none' 500 '/page [] without at none top'
done
kept='/page [#one] with at one'
for mode in --async --threads; do
	check "frames$mode" "$mode" frames 4000 "301/none $kept,302/none $kept,303/none $kept,307/none $kept,308/none $kept,302/own /page [#two] with at two,302/empty /page [] with at none,302/twice $kept,302/away $kept,fetch none /page false,fetch own /page false,fetch plain /page false false,xhr /page false,end"
done

# No request had a fragment in it (the log also tells of connections the browser closed before the answer's end).
if grep '^sent ' "$work/server.log"; then echo "FAIL requests"; failed=1; else echo "PASS requests"; fi

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
