#!/bin/sh
# Checks the dedicated workers of a page that is left and gone back to: while
# the page is put away they stand still, with their timers, their clocks and
# the messages sent to them, and go on when it is shown again; a page one of
# whose workers is at work, loads its script, waits for a request or has a
# stream of events is not put away, and its workers end with it.  What pagehide
# sends the workers is taken, in order, after the page is shown again (ten runs
# keep the page each time), a worker it terminates stays ended, and a page whose
# pagehide makes a worker that goes to work is not kept.  A loopback server
# (python3) answers.
# Last line: browser-worker-put-away-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-put-away-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
work=${1:-$root/build/tmp/browser-worker-put-away}
name=browser-worker-put-away-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/server.py" <<'PY'
import http.server, sys, threading, time

# Every page says its name and "script" as it is read, and "shown" when it is shown again from the pages kept.
HEAD = """<!DOCTYPE html><meta charset="utf-8"><title>x</title><script>
function say(what) { console.log('%(name)s ' + what); }
function make(text) { return new Worker(URL.createObjectURL(new Blob([text]))); }
say('script');
addEventListener('pageshow', function (e) { if (e.persisted) { say('shown'); if (self.back) back(); } });
addEventListener('keydown', function (e) { if (!e.altKey && e.key === 'n') location.href = '/other?%(name)s'; });
%(body)s
</script>"""

PAGES = {
    # The clock of a worker and of a worker of its own stood still, and what was sent as the page went is taken after.
    'rest': """
var tick = make("var n = 0, real = Date.now(), own = performance.now(); setInterval(function () { n++; }, 200);" +
	"onmessage = function () { var ran = performance.now() - own, lost = Date.now() - real - ran; postMessage('stood ' + (lost > 1000 && lost < 5000) + ' ticks ' + (Math.abs(ran - n * 200) < 500)); };");
var nest = make("var w = new Worker(URL.createObjectURL(new Blob(['var real = Date.now(), own = performance.now(); onmessage = function () { postMessage(Date.now() - real - (performance.now() - own) > 1000); };'])));" +
	"w.onmessage = function (e) { postMessage('nested stood ' + e.data); }; onmessage = function () { w.postMessage(0); };");
var echo = make("onmessage = function (e) { postMessage(e.data); };");
var got = [];
tick.onmessage = function (e) { say(e.data); nest.postMessage(0); };
nest.onmessage = function (e) { say(e.data); };
echo.onmessage = function (e) { got.push(e.data); if (e.data === 3) { say('echo ' + got.join()); tick.postMessage(0); } };
function back() { echo.postMessage(1); echo.postMessage(2); echo.postMessage(3); }""",
    # What pagehide sends waits for the page to be shown again; the worker it terminates hears nothing more.
    'heard': """
var echo = make("onmessage = function (e) { postMessage(e.data); };");
var gone = make("onmessage = function (e) { postMessage(e.data); };");
var got = [];
echo.onmessage = function (e) { got.push(e.data); if (e.data === 'back') say('echo ' + got.join()); };
gone.onmessage = function (e) { say('gone heard ' + e.data); };
addEventListener('pagehide', function () { echo.postMessage('one'); echo.postMessage('two'); gone.postMessage('one'); gone.terminate(); });
function back() { gone.postMessage('after'); echo.postMessage('back'); }""",
    # A worker made by pagehide is at work when it returns: the page goes, and is read again.
    'made': "addEventListener('pagehide', function () { make('for (;;);').postMessage(1); });",
    # A worker that never ends its script, one whose script is on its way, one that asks the server without a rest, and one with a stream of events.
    'spin': "make('postMessage(1); for (;;);').onmessage = function () { say('up'); };",
    'slow': "addEventListener('keydown', function (e) { if (e.key === 'n') new Worker('/slow.js'); });",
    'asks': "make('(function ask() { fetch(\"%(root)s/hit\").then(function () { ask(); }); })();');",
    'events': "make('new EventSource(\"%(root)s/stream\").onmessage = function () { postMessage(1); };').onmessage = function () { say('up'); };",
}

# The page gone to says whether the server is still asked, half a second after it came.
OTHER = """<!DOCTYPE html><title>other</title><script>
console.log('other script');
setTimeout(function () { console.log('other done'); }, 1500);
function hits() { return fetch('/hits').then(function (r) { return r.text(); }); }
if (location.search === '?asks')
	setTimeout(function () { hits().then(function (a) { setTimeout(function () { hits().then(function (b) { console.log('other asked meanwhile ' + (b - a > 0)); }); }, 500); }); }, 500);
</script>"""

lock = threading.Lock()
hits = [0]

class Handler(http.server.BaseHTTPRequestHandler):
    protocol_version = 'HTTP/1.1'
    def do_GET(self):
        path = self.path.split('?')[0][1:]
        kind = 'text/html'
        if path in PAGES:
            root = 'http://127.0.0.1:%d' % self.server.server_address[1]
            body = HEAD % {'name': path, 'body': PAGES[path].replace('%(root)s', root)}
        elif path == 'other':
            body = OTHER
        elif path == 'slow.js':
            time.sleep(10)
            kind, body = 'text/javascript', 'postMessage(1)'
        elif path == 'hit':
            with lock: hits[0] += 1
            time.sleep(0.02)
            kind, body = 'text/plain', 'ok'
        elif path == 'stream':
            self.send_response(200)
            self.send_header('Content-Type', 'text/event-stream')
            self.send_header('Connection', 'close')
            self.end_headers()
            try:
                self.wfile.write(b'data: 1\n\n')
                self.wfile.flush()
                time.sleep(30)
            except OSError:
                pass
            return
        elif path == 'hits':
            kind, body = 'text/plain', str(hits[0])
        else:
            kind, body = 'text/plain', ''
        data = body.encode()
        try:
            self.send_response(200)
            self.send_header('Content-Type', kind)
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        except OSError:
            pass
    def log_message(self, *a): pass

server = http.server.ThreadingHTTPServer(('127.0.0.1', 0), Handler)
server.daemon_threads = True
with open(sys.argv[1], 'w') as out: out.write(str(server.server_address[1]))
server.serve_forever()
PY

: > "$work/port"
"$python" -I "$work/server.py" "$work/port" &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT INT TERM
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do sleep 0.1; tries=$((tries + 1)); done
port=$(cat "$work/port")
status=0

# Opens a page, goes to the other one and back: the console is the lines given, in order.
run() {
	began=$(date +%s)
	got=$(BROWSER_WORKER=1 timeout 60 "$browser" --run --threads --follow=9 --async --settle-ms=4000 --key=n,z,alt+ArrowLeft,z "http://127.0.0.1:$port/$1" 2>&1)
	took=$(($(date +%s) - began))
	if [ "$got" = "$2" ] && [ "$took" -lt 25 ]; then
		echo "PASS $1"
	else
		echo "FAIL $1 ($took s)"
		printf '%s\n' "$got" | head -20
		status=1
	fi
}
run rest 'rest script
other script
other done
rest shown
rest echo 1,2,3
rest stood true ticks true
rest nested stood true'
tries=0
while [ "$tries" -lt 10 ] && [ "$status" -eq 0 ]; do
	run heard 'heard script
other script
other done
heard shown
heard echo one,two,back'
	tries=$((tries + 1))
done
run made 'made script
other script
other done
made script'
run spin 'spin script
spin up
other script
other done
spin script
spin up'
run slow 'slow script
other script
other done
slow script'
run asks 'asks script
other script
other asked meanwhile false
other done
asks script'
run events 'events script
events up
other script
other done
events script
events up'

if [ "$status" -eq 0 ]; then echo "$name: PASS"; else echo "$name: FAIL"; fi
exit "$status"
