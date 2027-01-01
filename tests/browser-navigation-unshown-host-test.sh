#!/bin/sh
# Checks a document not shown yet (it waits for a style sheet or a script, or
# is still coming) whose script starts a load that brings no document (a 204, a
# file to save): the document is then shown whole, as a view's first page and as
# its second, and a load that brings a document takes its place as ever.  Uses a
# local server.
# Last line: browser-navigation-unshown-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-navigation-unshown-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-navigation-unshown}
name=browser-navigation-unshown-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work/saved" || exit 1

# The server: /first goes on to /made with its query, whose words say what the document waits for and where its script goes.
cat > "$work/server.py" <<'PY'
import http.server, sys, time

FIRST = b'''<!DOCTYPE html><title>first</title><script>
console.log('T first');
setTimeout(function () { location.href = '/made' + location.search; }, 50);
</script>'''

HEAD = b'''<!DOCTYPE html><title>made</title><body><form method="post"></form><script>
var to = location.search.slice(1).split('-');
function leave() {
	if (to[2] === 'post') { document.forms[0].action = '/' + to[1]; document.forms[0].submit(); } else location.href = '/' + to[1];
}
if (to[2] === 'later') setTimeout(leave, 150); else leave();
setTimeout(function () {
	console.log('T made ' + document.readyState + ' ' + getComputedStyle(document.body).color + ' ' + (document.querySelector('p') ? 'whole' : 'short') +
		' ' + history.length);
}, 1800);
</script>'''

WAITS = {
    'sheet': b'<link rel="stylesheet" href="/slow.css">',
    'script': b'<script src="/slow.js"></script>',
    'coming': b'<b>' + b'x' * 5000 + b'</b><link rel="stylesheet" href="/slow.css">',
}
TAIL = b'<p>end</p><script>console.log("T parsed")</script>'


class Handler(http.server.BaseHTTPRequestHandler):
    def answer(self, status, headers, body):
        self.send_response(status)
        for key, value in headers:
            self.send_header(key, value)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except OSError:
            pass

    def do_POST(self):
        self.rfile.read(int(self.headers['Content-Length']))
        self.do_GET()

    def do_GET(self):
        path, _, query = self.path.partition('?')
        page = [('Content-Type', 'text/html; charset=utf-8'), ('Cache-Control', 'no-store')]
        if path == '/first':
            self.answer(200, page, FIRST)
        elif path == '/made':
            body = HEAD + WAITS[query.split('-')[0]]
            if query.startswith('coming'):
                # The rest comes only after the script's load was answered.
                self.send_response(200)
                for key, value in page:
                    self.send_header(key, value)
                self.end_headers()
                try:
                    self.wfile.write(body)
                    self.wfile.flush()
                    time.sleep(1.2)
                    self.wfile.write(TAIL)
                except OSError:
                    pass
            else:
                self.answer(200, page, body + TAIL)
        elif path == '/slow.css':
            time.sleep(0.6)
            self.answer(200, [('Content-Type', 'text/css')], b'body { color: rgb(1, 2, 3) }')
        elif path == '/slow.js':
            time.sleep(0.6)
            self.answer(200, [('Content-Type', 'text/javascript')], b'console.log("T script")')
        elif path == '/none':
            self.answer(204, [], b'')
        elif path == '/file':
            self.answer(200, [('Content-Type', 'text/plain'), ('Content-Disposition', 'attachment; filename=f.txt')], b'file')
        elif path == '/page':
            time.sleep(0.3)
            self.answer(200, page, b'<!DOCTYPE html><script>console.log("T page " + history.length)</script>')
        else:
            self.answer(404, page, b'')

    def log_message(self, *args):
        pass


server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server.daemon_threads = True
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

# Runs a case as the first page and as the second, and compares the lines the pages write with those expected, separated by commas.
failed=0
check() { # QUERY FIRST SECOND
	for mode in --async --threads; do
		for begin in made first; do
			expected=$2
			[ "$begin" = made ] || expected=$3
			timeout 60 "$browser" --run $mode --follow=9 --settle-ms=2600 --downloads="$work/saved" --width=480 --height=360 \
				"http://127.0.0.1:$port/$begin?$1" > "$work/$1-$begin$mode.out" 2>&1 || { echo "FAIL $1 $begin $mode (exit)"; failed=1; }
			seen=$(grep '^T ' "$work/$1-$begin$mode.out" | cut -c3- | paste -s -d, -)
			if [ "$seen" = "$expected" ]; then
				echo "ok   $1 $begin $mode"
			else
				echo "FAIL $1 $begin $mode: $seen ($expected expected)"
				failed=1
			fi
		done
	done
}
styled='made complete rgb(1, 2, 3)'
check sheet-none "parsed,$styled whole 1" "first,parsed,$styled whole 2"
check sheet-none-later "parsed,$styled whole 1" "first,parsed,$styled whole 2"
check sheet-none-post "parsed,$styled whole 1" "first,parsed,$styled whole 2"
check sheet-file "parsed,$styled whole 1" "first,parsed,$styled whole 2"
check script-none "script,parsed,made complete rgb(0, 0, 0) whole 1" "first,script,parsed,made complete rgb(0, 0, 0) whole 2"
check coming-none "$styled short 1" "first,$styled short 2"
check sheet-page "page 1" "first,page 2"
check script-page-later "page 1" "first,page 2"

if [ "$failed" -eq 0 ]; then echo "$name: PASS"; exit 0; fi
echo "$name: FAIL"
exit 1
