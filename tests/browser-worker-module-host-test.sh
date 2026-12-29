#!/bin/sh
# Checks a dedicated worker of type 'module': which scripts run and which fail
# with an error event at the Worker, import.meta.url and relative imports across
# redirects, how an uncaught exception reaches the owner, top-level await,
# import() and its failure, the headers and credentials of the fetches, object
# and data: URLs, and a terminate or a navigation while an imported module is on
# its way.  A loopback server (python3) answers on two ports.
# Last line: browser-worker-module-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-module-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
work=${1:-$root/build/tmp/browser-worker-module}
name=browser-worker-module-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/server.py" <<'EOT'
import http.server, os, sys, threading, time

J = 'text/javascript'
P = {
    '/dep.js': (200, J, 'export var d="dep";postMessage(["dep",import.meta.url]);'),
    '/dep/in.js': (200, J, 'import {d} from "../dep.js";export var i=d+"!"'),
    '/ok.js': (200, J, 'import {i} from "./dep/in.js";postMessage(["ok",import.meta.url,location.href,i,typeof importScripts,this===undefined,self.name]);onmessage=e=>postMessage(["got",e.data]);'),
    '/text.js': (200, 'text/plain', 'postMessage("text")'),
    '/none.js': (200, None, 'postMessage("none")'),
    '/404.js': (404, J, '1'),
    '/syn.js': (200, J, 'var a = 1;\n  var = 3;'),
    '/throw.js': (200, J, 'postMessage("before");\n  throw new TypeError("boom");'),
    '/miss.js': (200, J, 'import "./nope.js";postMessage("ran")'),
    '/bare.js': (200, J, 'import "bare";postMessage("ran")'),
    '/depsyn.js': (200, J, 'import "./syn.js";postMessage("ran")'),
    '/depthrow.js': (200, J, 'import "./throw.js";postMessage("ran")'),
    '/alive.js': (200, J, 'onmessage=e=>postMessage(["got",e.data]);\n  throw new TypeError("still");'),
    '/noexp.js': (200, J, 'import {zz} from "./dep.js";postMessage("ran")'),
    '/tla.js': (200, J, 'postMessage("a");onmessage=e=>postMessage(["got",e.data]);await new Promise(r=>setTimeout(r,200));postMessage("b");'),
    '/imps.js': (200, J, 'try{importScripts("dep.js")}catch(e){postMessage([e.name,e.message])}'),
    '/dyn.js': (200, J, 'import("./dep.js").then(m=>postMessage(["m",m.d]),e=>postMessage(["x",String(e)]))'),
    '/dynbad.js': (200, J, 'import("./nope.js").catch(e=>postMessage([e.name,e.message]))'),
    '/classic.js': (200, J, 'import("./dep.js").then(m=>postMessage(["cm",m.d]),e=>postMessage(["x",String(e)]));'),
    '/self.js': (200, J, 'import * as me from "./self.js";export var v=1;postMessage(["self",me.v])'),
    '/slowchild.js': (200, J, 'import "./slow.js";postMessage("ran")'),
    '/quick.js': (200, J, 'postMessage("quick")'),
}

class H(http.server.BaseHTTPRequestHandler):
    def do_POST(s):
        s.send_response(200)
        s.end_headers()

    def do_GET(s):
        p = s.path.split('?')[0]
        headers = []
        if p == '/redir.js' or p == '/xredir.js':
            s.send_response(302)
            s.send_header('Location', '/dep/r.js' if p == '/redir.js' else 'http://localhost:%d/ok.js' % other)
            s.end_headers()
            return
        # The order of the header lines is not looked at.
        told = ' | '.join(sorted(k + ': ' + v for k, v in s.headers.items()
            if k.lower().startswith('sec-fetch') or k.lower() in ('cookie', 'origin')))
        if p == '/dep/r.js':
            c = 200, J, 'import "../dep.js";postMessage(["r",import.meta.url,location.href])'
        elif p in ('/ck.js', '/ckc.js'):
            c = 200, J, 'export var ck=' + repr(told)
            headers = [('Access-Control-Allow-Origin', s.headers.get('Origin') or '*'), ('Access-Control-Allow-Credentials', 'true')]
        elif p == '/hdr.js':
            c = 200, J, 'postMessage(' + repr(told) + ')'
        elif p == '/same.js':
            c = 200, J, 'import {ck} from "./ck.js";postMessage(ck)'
        elif p == '/cross.js':
            c = 200, J, 'import {ck} from "http://localhost:%d/ckc.js";postMessage(ck)' % other
        elif p == '/slow.js':
            time.sleep(10)
            c = 200, J, 'postMessage("slow")'
        elif p.endswith('.html'):
            c = 200, 'text/html', open(work + p).read()
            headers = [('Set-Cookie', 'ck=1')]
        else:
            c = P.get(p, (404, 'text/plain', 'x'))
        s.send_response(c[0])
        if c[1]:
            s.send_header('Content-Type', c[1])
        for h in headers:
            s.send_header(*h)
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

cat > "$work/page.html" <<'EOT'
<!doctype html>
<script>
function log() { console.log('RES ' + [].join.call(arguments, ' ')); }
onerror = function (m, f, l, c, e) { log('WIN', m, f, l, c, String(e)); return true; };
function run(n, u, o, then) {
	return new Promise(function (r) {
		var w;
		try { w = new Worker(u, Object.assign({ type: 'module', name: 'N' }, o || {})); }
		catch (e) { log(n, 'threw', e.name + ': ' + e.message); r(); return; }
		w.onmessage = function (e) { log(n, 'msg', JSON.stringify(e.data)); };
		w.onerror = function (e) { log(n, 'error', e.constructor.name, e.cancelable, e.message, e.filename, e.lineno, e.colno); };
		w.onmessageerror = function () { log(n, 'msgerr'); };
		w.postMessage('hello');
		if (then) then(w);
		setTimeout(function () { w.terminate(); r(); }, 700);
	});
}
function b(t, type) { return URL.createObjectURL(new Blob([t], type === undefined ? {} : { type: type })); }
(async function () {
	for (var f of ['ok', 'text', 'none', '404', 'redir', 'xredir', 'syn', 'throw', 'miss', 'bare', 'depsyn', 'depthrow', 'alive', 'noexp', 'tla', 'imps', 'dyn', 'dynbad', 'self', 'hdr'])
		await run(f, f + '.js');
	await run('classic', 'classic.js', { type: 'classic' });
	for (var c of ['omit', 'same-origin', 'include']) {
		await run('hdr-' + c, 'hdr.js', { credentials: c });
		await run('same-' + c, 'same.js', { credentials: c });
		await run('cross-' + c, 'cross.js', { credentials: c });
	}
	var u = b('postMessage([import.meta.url.slice(0,9),location.href.slice(0,9)])', 'text/javascript');
	var p = run('blob', u);
	URL.revokeObjectURL(u);
	await p;
	await run('blobnotype', b('postMessage(1)'));
	await run('blobplain', b('postMessage(1)', 'text/plain'));
	await run('blobimp', b('import {d} from "' + new URL('dep.js', location) + '";postMessage(d)', 'text/javascript'));
	await run('blobrel', b('import {d} from "./dep.js";postMessage(d)', 'text/javascript'));
	await run('data', 'data:text/javascript,postMessage([import.meta.url.slice(0,9),origin])');
	await run('dataplain', 'data:text/plain,postMessage(1)');
	await run('dataimp', 'data:text/javascript,import "' + new URL('ck.js', location) + '";postMessage(2)');
	log('END');
})();
</script>
EOT

cat > "$work/term.html" <<'EOT'
<!doctype html>
<script>
var w = new Worker('slowchild.js', { type: 'module' });
w.onmessage = w.onerror = function () { console.log('RES term event'); };
setTimeout(function () {
	w.terminate();
	console.log('RES term asked');
	var started = Date.now();
	var n = new Worker('quick.js', { type: 'module' });
	n.onmessage = function () { console.log('RES term next ' + (Date.now() - started < 1000)); n.terminate(); };
}, 1000);
</script>
EOT
cat > "$work/away.html" <<'EOT'
<!doctype html>
<script>
var w = new Worker('slowchild.js', { type: 'module' });
w.onmessage = w.onerror = function () { console.log('RES away event'); };
setTimeout(function () { location.href = 'next.html'; }, 1000);
</script>
EOT
cat > "$work/next.html" <<'EOT'
<!doctype html>
<script>console.log('RES next shown');</script>
EOT

failed=0
# Runs one page, its output in $work/NAME.out (the page's own navigation is followed once).
run() {
	BROWSER_WORKER=1 timeout 90 "$browser" --run --async --threads --follow=1 --settle-ms=50000 "$2" > "$work/$1.out" 2>&1
	status=$?
	[ "$status" -eq 0 ] || { echo "$1: exit $status"; failed=1; }
}
# The lines of one name of one run, in the order they came.
lines() {
	grep -E "^RES $2( |\$)" "$work/$1.out" | cut -d ' ' -f 3- | sed -e "s|localhost:$port|localhost:A|g" -e "s|localhost:$other|localhost:B|g"
}
expect() {
	got=$(lines "$1" "$2")
	if [ "$got" != "$3" ]; then
		printf '%s %s: expected\n%s\ngot\n%s\n' "$1" "$2" "$3" "$got"
		failed=1
	fi
}

run page "http://localhost:$port/page.html"

A=http://localhost:A
refused='error Event true    '
expect page ok "msg [\"dep\",\"$A/dep.js\"]
msg [\"ok\",\"$A/ok.js\",\"$A/ok.js\",\"dep!\",\"function\",true,\"N\"]
msg [\"got\",\"hello\"]"
expect page redir "msg [\"dep\",\"$A/dep.js\"]
msg [\"r\",\"$A/dep/r.js\",\"$A/dep/r.js\"]"
expect page blob 'msg ["blob:http","blob:http"]'
expect page blobimp "msg [\"dep\",\"$A/dep.js\"]
msg \"dep\""
expect page data 'msg ["data:text","null"]'
expect page dataimp 'msg 2'
expect page self 'msg ["self",1]'
expect page dyn "msg [\"dep\",\"$A/dep.js\"]
msg [\"m\",\"dep\"]"
expect page classic "msg [\"dep\",\"$A/dep.js\"]
msg [\"cm\",\"dep\"]"

# A script or a graph that does not load: an Event at the Worker, nothing at the window and no script.
for n in text none 404 xredir syn miss bare depsyn noexp blobnotype blobplain blobrel dataplain; do
	expect page "$n" "$refused"
done

# A script that loads and throws: what came before arrives, then the ErrorEvent, then window.onerror.
# The engine places a throw at its statement (column 3), as for a classic worker.
thrown="error ErrorEvent true Uncaught TypeError: boom $A/throw.js 2 3"
expect page throw "msg \"before\"
$thrown"
expect page depthrow "msg \"before\"
$thrown"
# The worker whose script threw is still there and answers.
expect page alive "error ErrorEvent true Uncaught TypeError: still $A/alive.js 2 3
msg [\"got\",\"hello\"]"
expect page WIN "Uncaught TypeError: boom $A/throw.js 2 3 null
Uncaught TypeError: boom $A/throw.js 2 3 null
Uncaught TypeError: still $A/alive.js 2 3 null"

expect page tla 'msg "a"
msg ["got","hello"]
msg "b"'
expect page imps "msg [\"TypeError\",\"Failed to execute 'importScripts' on 'WorkerGlobalScope': Module scripts don't support importScripts().\"]"
expect page dynbad "msg [\"TypeError\",\"Failed to fetch dynamically imported module: $A/nope.js\"]"

root_head='Sec-Fetch-Dest: worker | Sec-Fetch-Mode: same-origin | Sec-Fetch-Site: same-origin'
own_import="Origin: $A | Sec-Fetch-Dest: worker | Sec-Fetch-Mode: cors | Sec-Fetch-Site: same-origin"
cross_import="Origin: $A | Sec-Fetch-Dest: worker | Sec-Fetch-Mode: cors | Sec-Fetch-Site: same-site"
expect page hdr "msg \"Cookie: ck=1 | $root_head\""
expect page hdr-omit "msg \"$root_head\""
expect page same-omit "msg \"$own_import\""
expect page cross-omit "msg \"$cross_import\""
expect page hdr-same-origin "msg \"Cookie: ck=1 | $root_head\""
expect page same-same-origin "msg \"Cookie: ck=1 | $own_import\""
expect page cross-same-origin "msg \"$cross_import\""
expect page hdr-include "msg \"Cookie: ck=1 | $root_head\""
expect page same-include "msg \"Cookie: ck=1 | $own_import\""
expect page cross-include "msg \"Cookie: ck=1 | $cross_import\""

# A module worker of a local file: its relative imports load, and an exception is the script's.
mkdir -p "$work/file/dep" || exit 1
printf 'import {i} from "./dep/in.js";postMessage(i)' > "$work/file/ok.js"
printf 'export var i = "in"' > "$work/file/dep/in.js"
printf 'postMessage("before");throw new TypeError("boom")' > "$work/file/throw.js"
cat > "$work/file/page.html" <<'EOT'
<!doctype html>
<script>
function start(n, u) {
	var w = new Worker(u, { type: 'module' });
	w.onmessage = function (e) { console.log('RES ' + n + ' msg ' + JSON.stringify(e.data)); };
	w.onerror = function (e) { e.preventDefault(); console.log('RES ' + n + ' error ' + e.constructor.name); };
	setTimeout(function () { w.terminate(); }, 700);
}
start('fok', 'ok.js');
start('fthrow', 'throw.js');
</script>
EOT
run file "file://$work/file/page.html"
expect file fok 'msg "in"'
expect file fthrow 'msg "before"
error ErrorEvent'

# A terminate while an imported module is on its way: no event, and the next worker runs at once.
run term "http://localhost:$port/term.html"
expect term term 'asked
next true'

# A page left while an imported module is on its way hears nothing of its worker.
run away "http://localhost:$port/away.html"
expect away next shown
expect away away ''

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
