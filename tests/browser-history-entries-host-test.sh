#!/bin/sh
# Checks that Back and Forward go by the entries of the session history, not by documents: an entry a page pushed is
# gone back to with popstate alone (by the keys and by history.back() alike), a step past a document's first or last
# entry goes to the other document, and there is nothing before the first entry of the first one.  The values expected
# are what HTML says and Chromium does.  Uses a local server.  tests/browser-history-entries-host-test.c checks the
# program's browser_view_go and browser_view_can_go.  Last line: browser-history-entries-host-test: PASS or FAIL.
#   BROWSER=path/to/browser LINUX_BUILD=dir sh tests/browser-history-entries-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
linux=${LINUX_BUILD:-$root/build/browser-linux}
browser=${BROWSER:-$linux/bin/browser}
work=${1:-$root/build/tmp/browser-history-entries}
name=browser-history-entries-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
[ -f "$linux/lib/libbrowser.so" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The program's test, against the build's library.
lib=$(cd "$linux/lib" && pwd)
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror -Iapps/keiland/include -I. tests/browser-history-entries-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$lib" -Wl,-rpath-link,"$lib" -o "$work/view-test" || { echo "$name: FAIL (build)"; exit 1; }

# Every page of the server says, as it is read, at each popstate and when it is shown again from the pages kept, which
# page it is, its state, what follows its path, and the number of entries of the history.  "a.html" and "b.html" are
# the program's test's, whose lines are shorter; "first" and "second" are the keys'.
cat > "$work/server.py" <<'PY'
import http.server, sys

FULL = """<!DOCTYPE html><meta charset="utf-8"><title>%(name)s</title><script>
function say(what) {
	console.log('%(name)s ' + what + ' ' + (history.state === null ? 'null' : history.state.p) + ' ' + (location.search || '-') + ' ' + history.length);
}
say('script');
addEventListener('popstate', function () { say('popstate'); });
addEventListener('pageshow', function (e) { if (e.persisted) say('shown'); });
addEventListener('keydown', function (e) {
	if (e.ctrlKey || e.altKey) return;
	if (e.key === 'p') history.pushState({ p: 'one' }, '', '?one');
	if (e.key === 'q') history.pushState({ p: 'two' }, '', '?two');
	if (e.key === 'n') location.href = '/second';
	if (e.key === 'b') history.back();
	if (e.key === 'f') history.forward();
});
</script>"""

SHORT = """<!DOCTYPE html><meta charset="utf-8"><title>%(name)s</title><script>
function say(what) {
	console.log('%(name)s ' + what + ' ' + (history.state === null ? 'null' : history.state.p));
}
say('script');
addEventListener('popstate', function () { say('popstate'); });
addEventListener('pageshow', function (e) { if (e.persisted) say('shown'); });
addEventListener('keydown', function (e) {
	if (e.key === 's') history.pushState({ p: 'same' }, '');
	if (e.key === 'n') location.href = 'b.html';
	if (e.key === 'w') {
		var end = Date.now() + 600;
		while (Date.now() < end);
		console.log('%(name)s done');
	}
});
</script>"""

PAGES = {'/first': FULL % {'name': 'first'}, '/second': FULL % {'name': 'second'},
         '/a.html': SHORT % {'name': 'a'}, '/b.html': SHORT % {'name': 'b'}}

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = PAGES.get(self.path.split('?')[0], '').encode()
        self.send_response(200 if body else 404)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
with open(sys.argv[1], 'w') as out:
    out.write('%d\n' % server.server_port)
server.serve_forever()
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

failed=0
timeout 120 "$work/view-test" "http://127.0.0.1:$port" > "$work/view.out" 2>&1 || failed=1
cat "$work/view.out"

# Gives the first page keys, one after the other, and compares what the pages say with the lines expected.
check() {
	for mode in --async --threads; do
		timeout 60 "$browser" --run $mode --follow=9 --settle-ms=500 --width=480 --height=360 --key="$2" "http://127.0.0.1:$port/first" > "$work/$1$mode.out" 2>&1 ||
			{ echo "FAIL $1 $mode (exit)"; failed=1; }
		printf '%s\n' "$3" | tr ',' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$mode.out"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
read1='first script null - 1'
steps='first popstate one ?one 3,first popstate null - 3,first popstate one ?one 3'
check keys p,q,alt+ArrowLeft,z,alt+ArrowLeft,z,alt+ArrowRight,z "$read1,$steps"
check script p,q,b,z,b,z,f,z "$read1,$steps"
# Past the first entry of the second page is the first page, and past its last is the second again.
check across n,p,alt+ArrowLeft,z,alt+ArrowLeft,z,alt+ArrowRight,z,alt+ArrowRight,z "$read1,second script null - 2,second popstate null - 3,first shown null - 3,second shown null - 3,second popstate one ?one 3"
# The page before is left at its last entry; there is nothing before its first.
check before p,n,alt+ArrowLeft,z,alt+ArrowLeft,z,alt+ArrowLeft,z,alt+ArrowRight,z,alt+ArrowRight,z "$read1,second script null - 3,first shown one ?one 3,first popstate null - 3,first popstate one ?one 3,second shown null - 3"

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
