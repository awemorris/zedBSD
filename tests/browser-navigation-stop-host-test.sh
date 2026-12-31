#!/bin/sh
# Checks that window.stop() in a top-level page gives up the navigation to another document: one the page asked for in
# the same script, one already being loaded, navigate()'s and a form's submission, and that a navigation asked for after
# it goes on.  Uses a local server whose other page answers late.
# Last line: browser-navigation-stop-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-navigation-stop-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-navigation-stop}
name=browser-navigation-stop-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The server: the page whose query names the case, and another page that comes after a while and says it did.
cat > "$work/server.py" <<'PY'
import http.server, sys, time

PAGE = b'''<!DOCTYPE html><meta charset="utf-8"><title>stop</title><form action="/slow"><input type="hidden" name="form"></form><script>
var cases = {
	sync: function () { location.href = '/slow?sync'; window.stop(); console.log('T stopped'); },
	later: function () { location.href = '/slow?later'; setTimeout(function () { window.stop(); console.log('T stopped'); }, 200); },
	navigate: function () {
		navigation.navigate('/slow?navigate').finished.catch(function (e) { console.log('T ' + e.name); });
		window.stop();
		console.log('T stopped');
	},
	form: function () { document.forms[0].submit(); window.stop(); console.log('T stopped'); },
	again: function () { location.href = '/slow?first'; window.stop(); location.href = '/slow?again'; }
};
setTimeout(function () {
	cases[location.search.slice(1)]();
	if (location.search !== '?again') setTimeout(function () { console.log('T still here ' + location.pathname); }, 1500);
}, 50);
</script>'''

class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path, _, query = self.path.partition('?')
        body = PAGE
        if path == '/slow':
            time.sleep(0.7)
            body = b'<!DOCTYPE html><script>console.log("T arrived " + location.search.split("=")[0])</script>'
        self.send_response(200)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def log_message(self, *args):
        pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
with open(sys.argv[1], 'w') as out:
    out.write('%d\n' % server.server_port)
server.serve_forever()
PY

# The server, stopped however the test ends.
server=
trap 'kill "$server" 2>/dev/null; wait "$server" 2>/dev/null' EXIT
trap 'exit 1' HUP INT TERM
: > "$work/port"
/usr/bin/python3 -I "$work/server.py" "$work/port" > "$work/server.log" 2>&1 &
server=$!
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do tries=$((tries + 1)); sleep 0.1; done
read -r port < "$work/port" || { echo "$name: FAIL (server)"; exit 1; }

# Runs a case and compares the lines the pages write with those expected, separated by commas.
failed=0
check() {
	for mode in --async --threads; do
		timeout 60 "$browser" --run $mode --follow=9 --settle-ms=2000 --width=480 --height=360 "http://127.0.0.1:$port/page?$1" > "$work/$1$mode.out" 2>&1 ||
			{ echo "FAIL $1 $mode (exit)"; failed=1; }
		grep '^T ' "$work/$1$mode.out" | cut -c3- > "$work/$1$mode.lines"
		printf '%s\n' "$2" | tr ',' '\n' > "$work/$1.expected"
		if diff "$work/$1.expected" "$work/$1$mode.lines"; then echo "PASS $1 $mode"; else echo "FAIL $1 $mode"; failed=1; fi
	done
}
check sync 'stopped,still here /page'
check later 'stopped,still here /page'
check navigate 'stopped,AbortError,still here /page'
check form 'stopped,still here /page'
check again 'arrived ?again'

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
