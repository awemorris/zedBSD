#!/bin/sh
# Checks a dedicated worker whose script comes from a server: what the
# constructor throws, which responses run and which fail with an error event at
# the Worker, the headers of the fetch, how an uncaught exception reaches the
# owner (nested workers too) and the console, messages posted before the answer,
# and a terminate or a navigation while the script is on its way.  A loopback
# server (python3) answers on two ports.
# Last line: browser-worker-fetch-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-fetch-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
work=${1:-$root/build/tmp/browser-worker-fetch}
name=browser-worker-fetch-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/server.py" <<'EOT'
import http.server, sys, threading, time

JS = 'text/javascript'
P = {
    '/ok.js': (200, JS, 'onmessage = e => postMessage(["got", e.data]); postMessage(["up", location.href, self.origin])'),
    '/plain.js': (200, 'text/plain', 'postMessage("plain")'),
    '/none.js': (200, None, 'postMessage("nomime")'),
    '/404.js': (404, JS, 'postMessage(1)'),
    '/syn.js': (200, JS, 'var a = 1;\n  var = 3;'),
    '/throw.js': (200, JS, 'postMessage("before");\nonmessage = e => { throw new Error("late " + e.data) };\n  throw new TypeError("boom");'),
    '/rej.js': (200, JS, 'Promise.reject(new Error("rj")); postMessage("rej")'),
    '/onerr.js': (200, JS, 'self.onerror = function (m, f, l, c, e) { postMessage(["own", m, String(e)]); return true }; throw 5'),
    '/str.js': (200, JS, 'throw {a: 1}'),
    '/child.js': (200, JS, '''var w = new Worker("grandchild.js");
w.onmessage = e => postMessage("grandchild " + e.data);
w.onerror = e => postMessage("child-Worker " + e.message);
self.onerror = (m, f, l, c, e) => { postMessage("child-self " + m + " " + e) };'''),
    '/grandchild.js': (200, JS, 'self.onerror = m => { postMessage("x") }; throw new Error("gc")'),
    '/slow.js': (200, JS, 'postMessage("slow")'),
    '/later.js': (200, JS, 'var got = []; onmessage = e => { got.push(e.data); if (got.length === 100) postMessage(got.join()) }'),
}

class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        p = s.path.split('?')[0]
        if p == '/redir.js' or p == '/redirthrow.js':
            s.send_response(302)
            s.send_header('Location', '/ok.js' if p == '/redir.js' else '/throw.js')
            s.end_headers()
            return
        if p == '/xredir.js':
            s.send_response(302)
            s.send_header('Location', 'http://localhost:%d/ok.js' % other)
            s.end_headers()
            return
        if p == '/drop.js':
            s.close_connection = True
            return
        if p == '/slow.js':
            time.sleep(3)
        if p == '/later.js':
            time.sleep(0.5)
        if p == '/hdr.js':
            c = 200, JS, 'postMessage(' + repr(' | '.join(k + ': ' + v for k, v in s.headers.items()
                if k.lower().startswith('sec-fetch') or k.lower() in ('cookie', 'referer', 'accept', 'origin'))) + ')'
        elif p.endswith('.html'):
            c = 200, 'text/html', open(work + p).read()
        else:
            c = P.get(p, (404, 'text/plain', 'x'))
        s.send_response(c[0])
        if c[1]:
            s.send_header('Content-Type', c[1])
        if p == '/page.html':
            s.send_header('Set-Cookie', 'ck=1')
        body = c[2].encode()
        s.send_header('Content-Length', str(len(body)))
        s.end_headers()
        s.wfile.write(body)

    def log_message(s, *a):
        pass

work = sys.argv[1]
a = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
b = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
other = b.server_address[1]
open(work + '/ports.tmp', 'w').write('%d %d\n' % (a.server_address[1], other))
import os
os.rename(work + '/ports.tmp', work + '/ports')
threading.Thread(target=a.serve_forever, daemon=True).start()
b.serve_forever()
EOT

: > "$work/ports"
"$python" -I "$work/server.py" "$work" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
tries=0
while [ ! -s "$work/ports" ] && [ "$tries" -lt 50 ]; do
	sleep 0.2
	tries=$((tries + 1))
done
[ -s "$work/ports" ] || { echo "$name: FAIL (server)"; exit 1; }
read -r port other < "$work/ports"

cat > "$work/page.html" <<EOT
<!DOCTYPE html>
<script>
var OTHER = $other;
EOT
cat >> "$work/page.html" <<'EOT'
function note(key, value) { console.log('RES ' + key + ' ' + value); }
window.onerror = function (m, f, l, c, e) { note('win', [m, f.replace(location.origin, ''), l, c, e].join()); };
function make(key, url, options) {
	try {
		var w = new Worker(url, options);
		w.onmessage = function (e) { note(key, 'msg ' + JSON.stringify(e.data).split(location.origin).join('')); };
		w.onerror = function (e) {
			note(key, 'err ' + e.constructor.name + ' ' + [e.message, String(e.filename).replace(location.origin, ''), e.lineno, e.colno, e.error, e.cancelable, e.bubbles].join());
		};
		return w;
	} catch (e) {
		note(key, 'THROW ' + e.name + ': ' + e.message.split(location.origin).join('').split(':' + OTHER).join(':OTHER'));
	}
}
try { new Worker(); } catch (e) { note('noargs', e.name + ': ' + e.message); }
make('about', 'about:blank');
make('js', 'javascript:""');
make('unsup', 'unsupported:x');
make('xport', 'http://127.0.0.1:' + OTHER + '/ok.js');
make('bad', 'http://[');
make('file', 'file:///etc/x.js');
make('type', 'ok.js', { type: 'foo' });
make('cred', 'ok.js', { credentials: 'x' });
make('ok', 'ok.js', { name: 'nm' }).postMessage(7);
make('plain', 'plain.js');
make('none', 'none.js');
make('redir', 'redir.js');
make('redirthrow', 'redirthrow.js');
var blob = URL.createObjectURL(new Blob(['postMessage("blob")']));
make('blob', blob);
URL.revokeObjectURL(blob);
make('data', 'data:,postMessage("data")');
make('404', '404.js');
make('xredir', 'xredir.js');
make('blobgone', 'blob:' + location.origin + '/1234');
make('drop', 'drop.js');
make('module', 'ok.js', { type: 'module' });
make('hdr', 'hdr.js');
make('syn', 'syn.js');
make('throw', 'throw.js').postMessage('m');
make('rej', 'rej.js');
make('onerr', 'onerr.js');
make('str', 'str.js');
make('prev', 'str.js').addEventListener('error', function (e) { e.preventDefault(); });
var child = make('child', 'child.js');
var later = make('later', 'later.js');
for (var i = 0; i < 100; i++) later.postMessage(i);
var gone = make('gone', 'slow.js');
setTimeout(function () { gone.terminate(); }, 100);
</script>
EOT

cat > "$work/term.html" <<'EOT'
<!DOCTYPE html>
<script>
var w = new Worker('slow.js');
w.onmessage = w.onerror = function () { console.log('RES term event'); };
setTimeout(function () { w.terminate(); console.log('RES term asked'); }, 100);
</script>
EOT
cat > "$work/away.html" <<'EOT'
<!DOCTYPE html>
<script>
var w = new Worker('slow.js');
w.onmessage = w.onerror = function () { console.log('RES away event'); };
setTimeout(function () { location.href = 'next.html'; }, 100);
</script>
EOT
cat > "$work/next.html" <<'EOT'
<!DOCTYPE html>
<script>console.log('RES next shown');</script>
EOT
cat > "$work/off.html" <<'EOT'
<!DOCTYPE html>
<script>console.log('RES worker ' + typeof Worker);</script>
EOT

failed=0
# Runs one page, its output in $work/NAME.out (the page's own navigation is followed once).
run() {
	BROWSER_WORKER=$3 timeout 60 "$browser" --run --async --threads --follow=1 "http://127.0.0.1:$port/$2" > "$work/$1.out" 2>&1
	status=$?
	[ "$status" -eq 0 ] || { echo "$1: exit $status"; failed=1; }
}
# The lines of one key of one run, in the order they came.
lines() {
	grep "^RES $2 " "$work/$1.out" | cut -d ' ' -f 3-
}
expect() {
	got=$(lines "$1" "$2")
	if [ "$got" != "$3" ]; then
		printf '%s %s: expected\n%s\ngot\n%s\n' "$1" "$2" "$3" "$got"
		failed=1
	fi
}
# How many lines of a run are exactly a text.
count() {
	grep -c -x -F "$2" "$work/$1.out"
}
expect_count() {
	got=$(count "$1" "$2")
	if [ "$got" != "$3" ]; then
		echo "$1: '$2' $3 time(s) expected, got $got"
		failed=1
	fi
}

started=$(date +%s%N)
run page page.html 1
ended=$(date +%s%N)
denied() { echo "THROW SecurityError: Failed to construct 'Worker': Script at '$1' cannot be accessed from origin ''."; }
expect page noargs "TypeError: Failed to construct 'Worker': 1 argument required, but only 0 present."
expect page about "$(denied about:blank)"
expect page js "$(denied 'javascript:""')"
expect page unsup "$(denied unsupported:x)"
expect page xport "$(denied http://127.0.0.1:OTHER/ok.js)"
expect page file "$(denied file:///etc/x.js)"
expect page bad "THROW SyntaxError: Failed to construct 'Worker': 'http://[' is not a valid URL."
expect page type "THROW TypeError: Failed to construct 'Worker': Failed to read the 'type' property from 'WorkerOptions': The provided value 'foo' is not a valid enum value of type WorkerType."
expect page cred "THROW TypeError: Failed to construct 'Worker': Failed to read the 'credentials' property from 'WorkerOptions': The provided value 'x' is not a valid enum value of type RequestCredentials."
expect page ok 'msg ["up","/ok.js",""]
msg ["got",7]'
expect page plain 'msg "plain"'
expect page none 'msg "nomime"'
expect page redir 'msg ["up","/ok.js",""]'
expect page redirthrow 'msg "before"
err ErrorEvent Uncaught TypeError: boom,/throw.js,3,3,,true,false'
expect page blob 'msg "blob"'
expect page data 'msg "data"'
for key in 404 xredir blobgone drop; do
	expect page "$key" 'err Event ,undefined,,,,true,false'
done
expect page module 'msg ["up","/ok.js",""]'
case $(lines page hdr) in
*"Accept: */* | Sec-Fetch-Site: same-origin | Sec-Fetch-Mode: same-origin | Sec-Fetch-Dest: worker | Referer: /page.html | Cookie: ck=1"*) ;;
*) echo "page hdr: got '$(lines page hdr)'"; failed=1 ;;
esac
expect page syn "err ErrorEvent Uncaught SyntaxError: Unexpected token '=',/syn.js,2,7,,true,false"
expect page throw 'msg "before"
err ErrorEvent Uncaught TypeError: boom,/throw.js,3,3,,true,false
err ErrorEvent Uncaught Error: late m,/throw.js,2,20,,true,false'
expect page rej 'msg "rej"'
expect page onerr 'msg ["own","Uncaught 5","5"]'
expect page str 'err ErrorEvent Uncaught [object Object],/str.js,1,1,,true,false'
expect page prev 'err ErrorEvent Uncaught [object Object],/str.js,1,1,,true,false'
expect page child 'msg "grandchild x"
msg "child-Worker Uncaught Error: gc"
msg "child-self Uncaught Error: gc null"
err ErrorEvent Uncaught Error: gc,/grandchild.js,1,43,,true,false'
expect page later "msg \"$(seq -s , 0 99)\""
expect page gone ''
# window.onerror hears what the Worker did not cancel: not the failed fetches, not what was handled or cancelled.
# The order across workers is not fixed, so it is compared sorted.
got=$(lines page win | sort)
want=$(sort <<'EOW'
Uncaught SyntaxError: Unexpected token '=',/syn.js,2,7,
Uncaught TypeError: boom,/throw.js,3,3,
Uncaught TypeError: boom,/throw.js,3,3,
Uncaught Error: late m,/throw.js,2,20,
Uncaught [object Object],/str.js,1,1,
Uncaught Error: gc,/grandchild.js,1,43,
EOW
)
[ "$got" = "$want" ] || { printf 'page win: expected\n%s\ngot\n%s\n' "$want" "$got"; failed=1; }
# One console line for each uncaught exception (boom is thrown by two workers), none for a cancelled one.
origin=http://127.0.0.1:$port
expect_count page "Uncaught TypeError: boom (at $origin/throw.js:3:3)" 2
expect_count page "Uncaught Error: late m (at $origin/throw.js:2:20)" 1
expect_count page "Uncaught [object Object] (at $origin/str.js:1:1)" 1
expect_count page "Uncaught Error: gc (at $origin/grandchild.js:1:43)" 1
[ $(( (ended - started) / 1000000 )) -lt 2500 ] || { echo "page: took $(( (ended - started) / 1000000 )) ms"; failed=1; }

# A terminate while the script is on its way drops the request: the program does not wait for the answer.
started=$(date +%s%N)
run term term.html 1
ended=$(date +%s%N)
expect term term asked
[ $(( (ended - started) / 1000000 )) -lt 2000 ] || { echo "term: took $(( (ended - started) / 1000000 )) ms"; failed=1; }

# A page left while the script is on its way hears nothing of its worker.
run away away.html 1
expect away next shown
expect away away ''

run off off.html 0
expect off worker undefined

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
