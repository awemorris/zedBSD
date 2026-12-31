#!/bin/sh
# Checks object URLs between a page and its dedicated workers: a URL a worker
# made is read by the page and by another worker, and the page's by a worker
# (fetch, XHR, importScripts, import(), a nested Worker, a frame, a picture);
# one revoked, of a worker or a window that is gone, or of another origin is not
# read.  The pages are opened from local files; one of them also from a
# loopback server (python3).  A large blob goes round many times.
# Last line: browser-worker-object-url-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-worker-object-url-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
python=${PYTHON:-/usr/bin/python3}
work=${1:-$root/build/tmp/browser-worker-object-url}
name=browser-worker-object-url-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# A worker's URLs read by others, and others' by a worker.
cat > "$work/url.html" <<'EOT'
<!doctype html><script>
function log() { console.log('RES ' + [].join.call(arguments, ' ')); }
var S = function (ms) { return new Promise(function (r) { setTimeout(r, ms); }); };
function b(t, type) { return URL.createObjectURL(new Blob([t], type === undefined ? {} : { type: type })); }
function mk(t, o) {
	var w = new Worker(b(t), o);
	w.q = [];
	w.onmessage = function (e) { w.q.push(e.data); if (w.k) w.k(); };
	w.next = async function () { while (!w.q.length) await new Promise(function (r) { w.k = r; }); return w.q.shift(); };
	return w;
}
async function f(u) { try { var r = await fetch(u); return await r.text() + '|' + r.headers.get('content-type') + '|' + r.status; } catch (e) { return String(e); } }
// The timer keeps the page running while the picture is on its way.
function img(u) { return new Promise(function (r) { var i = new Image; i.onload = function () { r('load ' + i.width); }; i.onerror = function () { r('error'); }; i.src = u; setTimeout(function () { r('no event'); }, 10000); }); }
var F = 'async function f(u){try{var r=await fetch(u);return await r.text()+"|"+r.headers.get("content-type")+"|"+r.status}catch(e){return String(e)}};';
(async function () {
	var w = mk('postMessage(URL.createObjectURL(new Blob(["gone"])))'), u = await w.next();
	log('live', await f(u));
	w.terminate(); await S(1500);
	log('afterterminate', await f(u));
	w = mk('postMessage(URL.createObjectURL(new Blob(["gone"])));close()'); u = await w.next(); await S(1500);
	log('afterclose', await f(u));
	w = mk('var u=URL.createObjectURL(new Blob(["x"]));postMessage(u);onmessage=()=>{URL.revokeObjectURL(u);postMessage("r")}');
	u = await w.next(); log('w', await f(u)); w.postMessage(0); await w.next(); await S(200);
	log('wrevoked', await f(u)); w.terminate();
	w = mk(F + 'onmessage=async e=>postMessage(await f(e.data))'); u = b('p', 'text/x-p'); w.postMessage(u);
	log('page1', await w.next()); w.postMessage(u + '#frag'); log('frag', await w.next()); URL.revokeObjectURL(u); w.postMessage(u); log('page2', await w.next());
	var w2 = mk('postMessage(URL.createObjectURL(new Blob(["sib"])));onmessage=()=>0'); u = await w2.next(); w.postMessage(u);
	log('sibling', await w.next());
	w = mk('onmessage=async e=>{try{importScripts(e.data);postMessage("ok "+self.zz)}catch(x){postMessage(x.name)}}'); u = b('self.zz=3'); w.postMessage(u);
	log('importScripts', await w.next());
	w = mk('onmessage=async e=>{try{var m=await import(e.data);postMessage("ok "+m.q)}catch(x){postMessage(String(x).slice(0,60))}}'); u = b('export var q=5', 'text/javascript'); w.postMessage(u);
	log('import()', await w.next());
	w = mk('onmessage=e=>{var x=new XMLHttpRequest;x.open("GET",e.data,false);x.send();postMessage(x.status+x.responseText+x.getResponseHeader("content-type"))}'); u = b('xx', 'text/x-q'); w.postMessage(u);
	log('xhr', await w.next());
	w = mk('onmessage=e=>{var c=new Worker(e.data);c.onmessage=m=>postMessage("child "+m.data);c.onerror=()=>postMessage("childerr")}'); u = b('postMessage(7)'); w.postMessage(u);
	log('nested', await w.next());
	w = mk('var c=new OffscreenCanvas(3,2);c.getContext("2d");c.convertToBlob().then(b=>postMessage(URL.createObjectURL(b)))'); u = await w.next();
	log('img', await img(u));
	u = b('noworker');
	var fr = document.createElement('iframe');
	fr.srcdoc = '<script>fetch(' + JSON.stringify(u) + ').then(r=>r.text()).then(t=>parent.log("iframe",t),e=>parent.log("iframe",String(e)))<\/script>';
	document.body.append(fr); await S(300);
	log('END');
})();
</script>
EOT

# URLs that are not another's to read, and a frame's that goes.
cat > "$work/owner.html" <<'EOT'
<!doctype html><script>
function log() { console.log('RES ' + [].join.call(arguments, ' ')); }
var F = 'async function f(u){try{var r=await fetch(u);return await r.text()}catch(e){return e.name}};onmessage=async e=>postMessage(await f(e.data))';
var B = function (t, y) { return URL.createObjectURL(new Blob([t], { type: y || 'text/javascript' })); };
var S = function (ms) { return new Promise(function (r) { setTimeout(r, ms); }); };
async function f(u) { try { var r = await fetch(u); return await r.text(); } catch (e) { return e.name; } }
function ask(w, u) { return new Promise(function (r) { w.onmessage = function (e) { r(e.data); }; w.postMessage(u); }); }
(async function () {
	var before = B('early'), w = new Worker(B(F));
	log('before', await ask(w, before));
	var d = new Worker('data:text/javascript,' + encodeURIComponent(F));
	log('datareadspage', await ask(d, before));
	var e = new Worker('data:text/javascript,postMessage(URL.createObjectURL(new Blob(["dd"])))');
	var u = await new Promise(function (r) { e.onmessage = function (x) { r(x.data); }; });
	log('pagereadsdata', u.slice(0, 10), await f(u));
	var fr = document.createElement('iframe');
	fr.srcdoc = '<script>w=new Worker(URL.createObjectURL(new Blob([""])));parent.got(URL.createObjectURL(new Blob(["fr"])))<\/script>';
	var g = new Promise(function (r) { window.got = r; });
	document.body.append(fr); u = await g;
	log('framelive', await ask(w, u));
	fr.remove(); await S(500);
	log('framegone', await ask(w, u));
	// A sandboxed frame's origin is its own: its worker does not read the page's URL.
	var sand = document.createElement('iframe');
	sand.sandbox = 'allow-scripts';
	var inner = 'onmessage=async e=>{try{postMessage(await(await fetch(e.data)).text())}catch(x){postMessage(x.name)}}';
	sand.srcdoc = '<script>var w=new Worker(URL.createObjectURL(new Blob([' + JSON.stringify(inner) + '])));w.onmessage=e=>parent.postMessage(e.data,"*");w.postMessage(' + JSON.stringify(before) + ')<\/script>';
	var told = new Promise(function (r) { window.addEventListener('message', function (e) { r(e.data); }); });
	document.body.append(sand);
	log('sandbox', await told);
	log('END');
})();
</script>
EOT

# Blob URLs that name a module's imports, a worker's script and what it imports.
cat > "$work/blob.html" <<'EOT'
<!doctype html><script>
function log() { console.log('RES ' + [].join.call(arguments, ' ')); }
function b(t, type) { return URL.createObjectURL(new Blob([t], type === undefined ? {} : { type: type })); }
function run(n, u, o, then) {
	return new Promise(function (r) {
		var w = new Worker(u, Object.assign({ type: 'module', name: 'N' }, o || {}));
		w.onmessage = function (e) { log(n, 'msg', JSON.stringify(e.data)); };
		w.onerror = function (e) { log(n, 'error', e.constructor.name); };
		if (then) then(w);
		setTimeout(function () { w.terminate(); r(); }, 700);
	});
}
var classic = { type: 'classic' };
(async function () {
	var v = b('export var q=5', 'text/javascript');
	await run('blobblob', b('import {q} from "' + v + '";postMessage(q)', 'text/javascript'));
	await run('wurl', b('postMessage(URL.createObjectURL(new Blob(["wbytes"],{type:"text/x-w"})))', 'text/javascript'), classic, function (w) {
		w.onmessage = async function (e) {
			try { var r = await fetch(e.data); log('wurl', 'fetched', await r.text(), r.headers.get('content-type')); } catch (x) { log('wurl', String(x)); }
		};
	});
	await run('late', b('onmessage=async e=>{try{var r=await fetch(e.data);postMessage([await r.text(),r.headers.get("content-type")])}catch(x){postMessage(String(x))}}', 'text/javascript'), classic, function (w) {
		var z = b('pbytes', 'text/x-p');
		w.postMessage(z);
	});
	await run('revoked', b('onmessage=async e=>{try{var r=await fetch(e.data);postMessage(await r.text())}catch(x){postMessage(x.name)}}', 'text/javascript'), classic, function (w) {
		var z = b('pbytes');
		URL.revokeObjectURL(z);
		w.postMessage(z);
	});
	var lib = b('self.k=41', 'text/javascript');
	await run('lib', b('importScripts("' + lib + '");onmessage=e=>postMessage(k+e.data)', 'text/javascript'), classic, function (w) { w.postMessage(1); });
	log('END');
})();
</script>
EOT

# A large blob made, read by the page and revoked, again and again.
cat > "$work/large.html" <<'EOT'
<!doctype html><script>
var SIZE = 8 << 20, ROUNDS = 200, read = 0, round = 0;
var source = 'onmessage=e=>{if(e.data){URL.revokeObjectURL(e.data)}var a=new Uint8Array(' + SIZE + ');a[a.length-1]=7;postMessage(URL.createObjectURL(new Blob([a])))}';
var w = new Worker(URL.createObjectURL(new Blob([source])));
w.onmessage = async function (e) {
	try {
		var bytes = new Uint8Array(await (await fetch(e.data)).arrayBuffer());
		if (bytes.length === SIZE && bytes[SIZE - 1] === 7) read++;
	} catch (x) { /* counted as not read */ }
	if (++round < ROUNDS) { w.postMessage(e.data); return; }
	console.log('RES large ' + read);
	w.terminate();
};
w.postMessage(null);
</script>
EOT

cat > "$work/server.py" <<'EOT'
import http.server, os, sys

class H(http.server.BaseHTTPRequestHandler):
    def do_GET(s):
        body = open(work + '/blob.html', 'rb').read()
        s.send_response(200)
        s.send_header('Content-Type', 'text/html')
        s.send_header('Content-Length', str(len(body)))
        s.end_headers()
        s.wfile.write(body)

    def log_message(s, *a):
        pass

work = sys.argv[1]
a = http.server.ThreadingHTTPServer(('127.0.0.1', 0), H)
open(work + '/port.tmp', 'w').write('%d\n' % a.server_address[1])
os.rename(work + '/port.tmp', work + '/port')
a.serve_forever()
EOT
: > "$work/port"
"$python" -I "$work/server.py" "$work" > "$work/server.log" 2>&1 &
server=$!
trap 'kill "$server" 2>/dev/null' EXIT
tries=0
while [ ! -s "$work/port" ] && [ "$tries" -lt 50 ]; do
	sleep 0.2
	tries=$((tries + 1))
done
[ -s "$work/port" ] || { echo "$name: FAIL (server)"; exit 1; }
read -r port < "$work/port"

failed=0
# Runs one page, its output in $work/NAME.out.
run() {
	BROWSER_WORKER=1 timeout 120 "$browser" --run --async --threads --settle-ms=60000 "$2" > "$work/$1.out" 2>&1
	status=$?
	[ "$status" -eq 0 ] || { echo "$1: exit $status"; failed=1; }
}
# The line of one key of one run.
expect() {
	line=$(grep "^RES $2\( \|\$\)" "$work/$1.out" | head -n 1)
	if [ "$line" != "RES $2 $3" ] && { [ -n "$3" ] || [ "$line" != "RES $2" ]; }; then
		echo "$1 $2: expected '$3', got '${line#RES $2 }'"
		failed=1
	fi
}

run url "file://$work/url.html"
expect url live 'gone||200'
expect url afterterminate 'TypeError: Failed to fetch'
expect url afterclose 'TypeError: Failed to fetch'
expect url w 'x||200'
expect url wrevoked 'TypeError: Failed to fetch'
expect url page1 'p|text/x-p|200'
expect url frag 'p|text/x-p|200'
expect url page2 'TypeError: Failed to fetch'
expect url sibling 'sib||200'
expect url importScripts 'ok 3'
expect url 'import()' 'ok 5'
expect url xhr '200xxtext/x-q'
expect url nested 'child 7'
expect url img 'load 3'
expect url iframe noworker
expect url END ''

run owner "file://$work/owner.html"
expect owner before early
expect owner datareadspage TypeError
expect owner pagereadsdata 'blob:null/ TypeError'
expect owner framelive fr
expect owner framegone TypeError
expect owner sandbox TypeError
expect owner END ''

# The same from a local file and from a server.
for where in file http; do
	if [ "$where" = file ]; then
		run "blob-$where" "file://$work/blob.html"
	else
		run "blob-$where" "http://127.0.0.1:$port/blob.html"
	fi
	expect "blob-$where" blobblob 'msg 5'
	expect "blob-$where" wurl 'fetched wbytes text/x-w'
	expect "blob-$where" late 'msg ["pbytes","text/x-p"]'
	expect "blob-$where" revoked 'msg "TypeError"'
	expect "blob-$where" lib 'msg 42'
	expect "blob-$where" END ''
done

# A large blob, many times over: every round is read, and the memory stays bounded.
BROWSER_WORKER=1 timeout 300 /usr/bin/time -o "$work/large.time" -f '%M' \
    "$browser" --run --async --threads --settle-ms=60000 "file://$work/large.html" > "$work/large.out" 2>&1
status=$?
[ "$status" -eq 0 ] || { echo "large: exit $status"; failed=1; }
expect large large 200
rss=$(tail -n 1 "$work/large.time")
echo "large: peak RSS $rss KiB"
[ "$rss" -le $((512 * 1024)) ] || { echo "large: too much memory"; failed=1; }

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
