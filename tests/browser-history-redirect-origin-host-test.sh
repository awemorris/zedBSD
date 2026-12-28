#!/bin/sh
# Checks that the history entries and states of a document are not handed to a document of another origin loaded for the
# same step of the history: a step a reload redirected to another origin (the step is then at the redirected URL, so that
# Back comes to the other origin's document and its own entries, and the first URL is not loaded again), and a document
# whose sandbox comes or goes between two loads of its URL.  The same origin's are handed over.  Uses a local server on
# two ports.
# Last line: browser-history-redirect-origin-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-history-redirect-origin-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-history-redirect-origin}
name=browser-history-redirect-origin-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# /KIND/TAG answers its visits in turn, the last answer repeating; any other path is a plain page.
cat > "$work/server.py" <<'PY'
import http.server, sys, threading

PAGE = b"""<!DOCTYPE html><meta charset="utf-8"><title>history</title><script>
function say(what) {
	var urls = [];
	try { urls = navigation.entries().map(function (e) { return e.url; }); } catch (e) { }
	var foreign = urls.filter(function (u) { return u.indexOf(location.origin + '/') !== 0; }).length;
	console.log(what + ' ' + location.pathname.split('/')[1] + ' ' + (self.origin === 'null' ? 'opaque' : 'web') + ' ' +
	    (history.state === null ? 'null' : history.state.p) + ' foreign ' + foreign);
}
say('script');
addEventListener('popstate', function () { say('popstate'); });
addEventListener('keydown', function (e) {
	if (e.ctrlKey) return;
	var here = location.pathname.split('/')[1];
	if (e.key === 'a') history.replaceState({ p: 'first-' + here }, '');
	if (e.key === 'p') history.pushState({ p: 'second-' + here }, '');
	if (e.key === 'n') location.href = '/next/0';
	if (e.key === 'b') history.back();
});
</script>"""
OK, STORE = (200, []), (200, [('Cache-Control', 'no-store')])
BOX = (200, [('Content-Security-Policy', 'sandbox allow-scripts'), ('Cache-Control', 'no-store')])
AWAY = (302, None)
KINDS = {'away': [OK, AWAY, OK], 'boxed': [STORE, BOX], 'unboxed': [BOX, STORE], 'same': [STORE]}
visits = {}

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        kind = self.path.split('/')[1]
        answers = KINDS.get(kind, [OK])
        visit = visits.get(self.path, 0)
        visits[self.path] = visit + 1
        status, headers = answers[min(visit, len(answers) - 1)]
        if headers is None:
            headers = [('Location', 'http://127.0.0.1:%d/other/0' % second.server_port)]
        body = PAGE if status == 200 else b''
        self.send_response(status)
        for header in headers:
            self.send_header(*header)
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

# Gives a page keys, one after the other, and compares what it says with the lines expected.
failed=0
check() {
	for mode in --async --threads; do
		timeout 60 "$browser" --run $mode --follow=9 --settle-ms=500 --width=480 --height=360 --key="$3" "http://127.0.0.1:$port/$2/$1$mode" > "$work/$1$mode.out" 2>&1 ||
			{ echo "FAIL $1 $mode (exit)"; failed=1; }
		printf '%s\n' "$4" | tr ',' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$mode.out"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
new='script next web null foreign 0'
check redirect away a,ctrl+r,a,p,n,b,z,b,z "script away web null foreign 0,script other web null foreign 0,$new,popstate other web first-other foreign 0"
check boxed_reload boxed a,p,ctrl+r,z 'script boxed web null foreign 0,script boxed opaque null foreign 0'
check boxed_back boxed a,n,b,z "script boxed web null foreign 0,$new,script boxed opaque null foreign 0"
check unboxed_reload unboxed a,p,ctrl+r,z 'script unboxed opaque null foreign 0,script unboxed web null foreign 0'
check same_back same a,p,n,b,z,b,z "script same web null foreign 0,$new,script same web second-same foreign 0,popstate same web first-same foreign 0"
check same_reload same a,p,ctrl+r,z,b,z 'script same web null foreign 0,script same web second-same foreign 0,popstate same web first-same foreign 0'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
