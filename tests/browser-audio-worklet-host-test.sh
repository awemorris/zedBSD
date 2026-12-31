#!/bin/sh
# Checks AudioWorklet's scope and addModule (bind/audio-worklet.c, bind/prelude/audio-worklet.js, and audioWorklet in
# bind/surface-js/web-audio.js) on the Linux host, with the pages in tests/browser-audio-worklet: the object and its
# port, how a module is fetched, run and refused, what its global holds, the frames it reads, a page's Content Security
# Policy, how a scope ends (close, a removed iframe, a page left, a context let go), the limit of scopes, a page that is
# gone back to, a page that is not secure, and a page without the variable that shows the names.  A loopback server
# (python3) answers on two ports.  Each row of the behaviour is named in a line "rowN: ok" or "rowN: FAIL".
# VM_GC_MOVE=64 VM_GC_BODIES=1 runs it with a collector that moves every young cell.
# Last line: browser-audio-worklet-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-audio-worklet-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
work=${1:-$root/build/tmp/browser-audio-worklet}
pages=$root/tests/browser-audio-worklet
name=browser-audio-worklet-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/server.py" <<'EOT'
import http.server, os, sys, threading, time

J = 'text/javascript'
M = {
    '/ok.js': (200, J, 'port.postMessage("ok")'),
    '/echo.js': (200, J, 'port.onmessage=function(e){port.postMessage(["echo",e.data])}'),
    '/mark.js': (200, J, 'globalThis.mark3="one"'),
    '/mark2.js': (200, J, 'port.postMessage(String(globalThis.mark3))'),
    '/cors.js': (200, J, 'port.postMessage("cors")'),
    '/nocors.js': (200, J, 'port.postMessage("nocors")'),
    '/404.js': (404, J, '1'),
    '/500.js': (500, J, '1'),
    '/text.js': (200, 'text/plain', '1'),
    '/imp404.js': (200, J, 'import "./404.js";'),
    '/syn.js': (200, J, 'var a = 1;\n  var = 3;'),
    '/depsyn.js': (200, J, 'import "./syn.js";'),
    '/noexp.js': (200, J, 'import {zz} from "./ok.js";'),
    '/bare.js': (200, J, 'import "bare";'),
    '/boom.js': (200, J, 'port.postMessage("before8");\n  throw new Error("boom8");'),
    '/depboom.js': (200, J, 'import "./boom2.js";'),
    '/boom2.js': (200, J, 'throw new Error("boom8 import");'),
    '/tla.js': (200, J, 'await new Promise(function(){});'),
    '/count.js': (200, J, 'port.postMessage("ran9")'),
    '/end.js': (200, J, 'port.postMessage("end")'),
    '/slow.js': (200, J, 'port.postMessage("slow")'),
    '/quick.js': (200, J, 'port.postMessage("quick")'),
    '/loop.js': (200, J, 'port.postMessage("looping");for(;;);'),
    '/sub/rel.js': (200, J, 'port.postMessage(import.meta.url)'),
    '/time.js': (200, J, 'port.onmessage=function(){port.postMessage([currentFrame,currentTime])}'),
    '/names.js': (200, J, '''
var here = ["sampleRate","currentFrame","currentTime","renderQuantumSize","port","console","globalThis","Object","Array",
  "Promise","Math","JSON","MessagePort","WorkletGlobalScope","AudioWorkletGlobalScope"];
var gone = ["self","window","fetch","setTimeout","setInterval","queueMicrotask","Blob","URL","MessageChannel","document",
  "XMLHttpRequest","Worker","WorkerGlobalScope","DedicatedWorkerGlobalScope","EventTarget","Event","addEventListener",
  "postMessage","onmessage","location","navigator","importScripts","performance","atob","structuredClone","TextEncoder"];
port.postMessage([here.filter(function(n){return !(n in globalThis)}), gone.filter(function(n){return n in globalThis}),
  sampleRate, renderQuantumSize, globalThis instanceof AudioWorkletGlobalScope, globalThis instanceof WorkletGlobalScope,
  Object.prototype.toString.call(globalThis), typeof console.log, port instanceof MessagePort]);
'''),
}

class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        p = s.path.split('?')[0]
        if p in ('/redir404.js', '/redirnocors.js'):
            s.send_response(302)
            s.send_header('Location', '/404.js' if p == '/redir404.js' else 'http://localhost:%d/nocors.js' % other)
            s.end_headers()
            return
        headers = []
        # What the server saw of the request's credentials, for a module to tell its page.
        told = ' | '.join(sorted(k.lower() + ': ' + v for k, v in s.headers.items() if k.lower() in ('cookie', 'origin')))
        if p in ('/ck.js', '/ckc.js'):
            c = 200, J, 'export var ck=' + repr(told)
        elif p == '/hdr.js':
            c = 200, J, 'port.postMessage(' + repr(told) + ')'
        elif p == '/same.js':
            c = 200, J, 'import {ck} from "./ck.js";port.postMessage(ck)'
        elif p == '/cross.js':
            c = 200, J, 'import {ck} from "http://localhost:%d/ckc.js";port.postMessage(ck)' % other
        elif p == '/impcross.js':
            c = 200, J, 'import "http://localhost:%d/cors.js";' % other
        elif p.endswith('.html') or p == '/helpers.js':
            c = 200, J if p.endswith('.js') else 'text/html', open(pages + p).read()
        else:
            c = M.get(p, (404, 'text/plain', 'x'))
        if p == '/slow.js':
            time.sleep(2)
        if p in ('/cors.js', '/ckc.js', '/hdr.js', '/same.js', '/cross.js', '/ck.js'):
            headers = [('Access-Control-Allow-Origin', s.headers.get('Origin') or '*'),
                ('Access-Control-Allow-Credentials', 'true')]
        body = c[2].encode()
        try:
            s.send_response(c[0])
            s.send_header('Content-Type', c[1])
            for h in headers:
                s.send_header(*h)
            s.send_header('Content-Length', str(len(body)))
            s.end_headers()
            s.wfile.write(body)
        except OSError:
            pass

    def log_message(s, *a):
        pass

work, pages = sys.argv[1], sys.argv[2]
a = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
b = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
a.daemon_threads = b.daemon_threads = True
other = b.server_address[1]
open(work + '/ports.tmp', 'w').write('%d %d\n' % (a.server_address[1], other))
os.rename(work + '/ports.tmp', work + '/ports')
threading.Thread(target=a.serve_forever, daemon=True).start()
b.serve_forever()
EOT

: > "$work/ports"
"$python" -I "$work/server.py" "$work" "$pages" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
tries=0
while [ ! -s "$work/ports" ] && [ "$tries" -lt 50 ]; do
	sleep 0.2
	tries=$((tries + 1))
done
[ -s "$work/ports" ] || { echo "$name: FAIL (server)"; exit 1; }
read -r port other < "$work/ports"

failures=0
: > "$work/all"

# Runs one page (its output in $work/NAME.out), with the variables that show Web Audio and the worklet.
run() {
	BROWSER_WORKER=1 BROWSER_WEBAUDIO=1 BROWSER_AUDIOWORKLET=1 BROWSER_AUTOPLAY=1 timeout 600 "$browser" --run \
		--async --threads --follow=1 --settle-ms=60000 "$2" > "$work/$1.out" 2>&1
	judge "$1" $?
}

# A run passes when the browser ended well, the page ran to its end and no check of it failed.
judge() {
	fails=$(grep -c '^RES FAIL' "$work/$1.out")
	passes=$(grep -c '^RES PASS' "$work/$1.out")
	ended=$(grep -c '^RES DONE' "$work/$1.out")
	grep '^RES ' "$work/$1.out" >> "$work/all"
	if [ "$2" -ne 0 ] || [ "$fails" -ne 0 ] || [ "$ended" -ne 1 ] || [ "$passes" -eq 0 ]; then
		echo "FAIL: $1 (status $2, $passes passed, $fails failed, done $ended)"
		grep '^RES FAIL' "$work/$1.out" | head -30
		failures=$((failures + 1))
	else
		echo "ok: $1 ($passes checks)"
	fi
}

A=http://localhost:$port
run main "$A/main.html?$other"
# The exception a module threw is told on the console.
if ! grep -v '^RES ' "$work/main.out" | grep -q 'boom8'; then
	echo "RES FAIL row8 nothing on the console" >> "$work/all"
	echo "FAIL: main (the exception is not on the console)"
	failures=$((failures + 1))
fi
run csp "$A/csp.html?$other"
run close "$A/close.html"
run frames "$A/frames.html"
run many "$A/many.html"
run limit "$A/limit.html"
run away "$A/away.html"

# A page with a scope is left and gone back to: it is read again.
got=$(BROWSER_WORKER=1 BROWSER_WEBAUDIO=1 BROWSER_AUDIOWORKLET=1 timeout 60 "$browser" --run --threads --follow=9 \
	--async --settle-ms=4000 --key=n,z,alt+ArrowLeft,z "$A/put-away.html" 2>&1)
want='put-away script
put-away up
other script
other done
put-away script
put-away up'
if [ "$got" = "$want" ]; then
	echo "ok: put-away"
	echo "RES PASS row20 the page is read again" >> "$work/all"
else
	echo "FAIL: put-away"
	printf '%s\n' "$got" | head -20
	echo "RES FAIL row20 the page was kept" >> "$work/all"
	failures=$((failures + 1))
fi

# A data: URL is not a secure context.
BROWSER_WEBAUDIO=1 BROWSER_AUDIOWORKLET=1 timeout 120 "$browser" --run --async --settle-ms=2000 \
	"data:text/html;base64,$(base64 -w0 "$pages/insecure.html")" > "$work/insecure.out" 2>&1
judge insecure $?
env -u BROWSER_AUDIOWORKLET BROWSER_WEBAUDIO=1 timeout 120 "$browser" --run --async --settle-ms=2000 "$A/hidden.html" \
	> "$work/hidden.out" 2>&1
judge hidden $?

# Every row of the behaviour.
row=1
while [ "$row" -le 20 ]; do
	passed=$(grep -c "^RES PASS row$row " "$work/all")
	failed=$(grep -c "^RES FAIL row$row " "$work/all")
	if [ "$passed" -gt 0 ] && [ "$failed" -eq 0 ]; then
		echo "row$row: ok"
	else
		echo "row$row: FAIL ($passed passed, $failed failed)"
		failures=$((failures + 1))
	fi
	row=$((row + 1))
done

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
