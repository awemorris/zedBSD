#!/bin/sh
# Checks what window.postMessage and MessagePort.postMessage do with a transferred
# ArrayBuffer inside one heap: the sender's is detached (with its views) and the
# receiver has the bytes, for a view, for a buffer named twice, beside a buffer
# that is copied, beside a port, and from the options; a list with a buffer twice
# or a detached one is a DataCloneError; a message that throws takes nothing.
# A transferred ImageBitmap or OffscreenCanvas leaves the sender's empty and
# the receiver has a picture or canvas of its own.  A message that holds an
# object a copy cannot carry yet (an ImageBitmap or OffscreenCanvas it does not
# transfer, CryptoKey, a stream) goes as it is and the sender keeps its buffers
# (a limit of this engine; a standard browser detaches them), a getter of the
# value runs once, and a Worker's messages stay as they were.
# Last line: browser-message-transfer-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-message-transfer-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-message-transfer}
name=browser-message-transfer-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT'
<!doctype html><meta charset=utf-8><body><script>
// One line per case: what the sender keeps and what the receiver gets.
function bytes(b) { return b instanceof ArrayBuffer || Object.prototype.toString.call(b) === '[object ArrayBuffer]' ? '[' + new Uint8Array(b).join() + ']' : String(b); }
function make(n) { var b = new ArrayBuffer(n || 4), u = new Uint8Array(b); for (var i = 0; i < u.length; i++) u[i] = i + 1; return b; }
function err(e) { return e.name; }
// The objects a copy cannot carry yet, made before the first case, and the bitmaps that are transferred (one for each way).
var bitmap, key, spares;
// Sends one of them beside a transferred buffer and tells what the sender keeps.
function keeps(send, value, list, more) {
  var b = make(), r = '';
  value.b = b;
  try { send(value, list.concat([b])); } catch (e) { r = err(e); }
  return function () { return (r ? r + ' ' : '') + b.byteLength + (more ? ' ' + more() : ''); };
}
var cases = {
  plain: function (send) { var b = make(); send(b, [b]); return function () { return b.byteLength; }; },
  view: function (send) { var b = make(8), v = new Uint16Array(b, 2, 2); send({ v: v }, [b]); return function () { return b.byteLength + '/' + v.length; }; },
  twice: function (send) { var b = make(); send({ a: b, c: b, d: new Uint8Array(b) }, [b]); return function () { return b.byteLength; }; },
  unlisted: function (send) { var b = make(), c = make(2); send({ a: b, c: c }, [b]); return function () { return b.byteLength + ' ' + c.byteLength; }; },
  unused: function (send) { var b = make(); send('text', [b]); return function () { return b.byteLength; }; },
  copy: function (send) { var b = make(); send(b); return function () { return b.byteLength; }; },
  options: function (send) { var b = make(); send(b, { transfer: [b] }); return function () { return b.byteLength; }; },
  duplicate: function (send) { var b = make(), r = ''; try { send(b, [b, b]); } catch (e) { r = err(e); } return function () { return r + ' ' + b.byteLength; }; },
  detached: function (send) { var b = make(), r = ''; structuredClone(b, { transfer: [b] }); try { send(1, [b]); } catch (e) { r = err(e); } return function () { return r + ' ' + b.byteLength; }; },
  getter: function (send) { var b = make(), r = ''; try { send({ get x() { throw new RangeError('x'); } }, [b]); } catch (e) { r = err(e); } return function () { return r + ' ' + b.byteLength; }; },
  uncloneable: function (send) { var b = make(), r = ''; try { send(function () { }, [b]); } catch (e) { r = err(e); } return function () { return r + ' ' + b.byteLength; }; },
  port: function (send) { var b = make(), c = new MessageChannel(), got = 'none'; c.port1.onmessage = function (e) { got = e.data; }; send({ b: b, p: c.port2 }, [c.port2, b]); return function () { return b.byteLength + ' ' + got; }; },
  iterable: function (send) { var r = ''; try { send({ f: function () { } }, { transfer: new Set() }); } catch (e) { r = err(e); } return function () { return 'sent' + r; }; },
  iterablebuffer: function (send) { var b = make(); send(b, { transfer: new Set([b]) }); return function () { return b.byteLength; }; },
  bitmap: function (send) { return keeps(send, { bm: bitmap }, [], function () { return bitmap.width; }); },
  bitmaplisted: function (send) { var m = spares.pop(); return keeps(send, { bm: m }, [m], function () { return m.width; }); },
  canvas: function (send) { var c = new OffscreenCanvas(3, 5); return keeps(send, { cv: c }, [c], function () { return c.width; }); },
  key: function (send) { return keeps(send, { ky: key }, []); },
  stream: function (send) { var s = new ReadableStream(); return keeps(send, { rs: s }, [s], function () { return s.locked; }); },
  keptfunction: function (send) { return keeps(send, { bm: bitmap, f: function () { } }, []); },
  keptduplicate: function (send) { return keeps(send, { bm: bitmap }, [bitmap, bitmap]); },
  bigint: function (send) { return keeps(send, { n: Object(1n) }, []); },
  tagged: function (send) { return keeps(send, { t: new Tagged() }, []); },
  emitter: function (send) { return keeps(send, { t: new Emitter() }, []); },
  node: function (send) { return keeps(send, { t: document.body }, []); },
  once: function (send) { var n = 0; return keeps(send, { get o() { n++; return bitmap; } }, [], function () { return n; }); }
};
function Tagged() { this.z = 7; }
Object.defineProperty(Tagged.prototype, Symbol.toStringTag, { value: 'Tagged' });
function Emitter() { this.z = 8; }
Emitter.prototype.addEventListener = Emitter.prototype.dispatchEvent = function () { };
function show(d, e) {
  if (d && d.n) return 'bigint ' + d.n + ' ' + bytes(d.b);
  if (d && d.t) return 'object ' + d.t.z + ' ' + bytes(d.b);
  if (d && d.v) return 'v ' + d.v.constructor.name + ' ' + d.v.length + ' ' + bytes(d.v.buffer);
  if (d && d.d) return 'same ' + (d.a === d.c && d.d.buffer === d.a) + ' ' + bytes(d.a);
  if (d && d.p) { d.p.postMessage('back'); return 'port ' + (d.p === e.ports[0]) + ' ' + e.ports.length + ' ' + bytes(d.b); }
  if (d && d.c) return bytes(d.a) + ' ' + bytes(d.c);
  if (d && d.f) return 'function ' + typeof d.f;
  if (d && d.bm) return 'bitmap ' + d.bm.width + 'x' + d.bm.height + ' ' + bytes(d.b);
  if (d && d.cv) return 'canvas ' + d.cv.width + 'x' + d.cv.height + ' ' + bytes(d.b);
  if (d && d.ky) return 'key ' + d.ky.type + ' ' + bytes(d.b);
  if (d && d.rs) return 'stream ' + typeof d.rs.getReader + ' ' + bytes(d.b);
  if (d && typeof d === 'object' && 'o' in d) return 'once ' + bytes(d.b);
  return bytes(d);
}
function run(kind, name) {
  var got = 'nothing', send, f;
  function done(e) { got = show(e.data, e); }
  function go() {
    var after;
    try { after = cases[name](send); } catch (e) { console.log(kind, name, 'THREW', err(e)); return; }
    setTimeout(function () { console.log('CASE', kind, name, '|', after(), '|', got); }, 150);
  }
  if (kind === 'channel') {
    var c = new MessageChannel();
    c.port2.onmessage = done;
    send = function (v, t) { t === undefined ? c.port1.postMessage(v) : c.port1.postMessage(v, t); };
    go();
  } else if (kind === 'self') {
    addEventListener('message', function on(e) { removeEventListener('message', on); done(e); });
    send = function (v, t) { t === undefined ? postMessage(v, '*') : Array.isArray(t) ? postMessage(v, '*', t) : postMessage(v, { targetOrigin: '*', transfer: t.transfer }); };
    go();
  } else {
    f = document.createElement('iframe');
    f.srcdoc = '<body>';
    f.onload = function () {
      f.contentWindow.addEventListener('message', done);
      send = function (v, t) { t === undefined ? f.contentWindow.postMessage(v, '*') : Array.isArray(t) ? f.contentWindow.postMessage(v, '*', t) : f.contentWindow.postMessage(v, { targetOrigin: '*', transfer: t.transfer }); };
      go();
    };
    document.body.append(f);
  }
}
// A Worker is of another heap: an ImageBitmap is copied to it, and what a copy cannot carry (an unlisted OffscreenCanvas, a key, a stream) is still a DataCloneError there.
function worker() {
  var url = URL.createObjectURL(new Blob(['onmessage = function (e) { postMessage(e.data.b.byteLength); };'], { type: 'text/javascript' }));
  var w = new Worker(url), answers = {}, lines = [];
  var values = {
    plain: function () { return 'text'; },
    bitmap: function () { return bitmap; },
    canvas: function () { return new OffscreenCanvas(3, 5); },
    key: function () { return key; },
    stream: function () { return new ReadableStream(); }
  };
  w.onmessage = function (e) { answers.got = (answers.got || []).concat([e.data]); };
  Object.keys(values).forEach(function (name) {
    var b = make(), r = '';
    try { w.postMessage({ x: values[name](), b: b }, [b]); } catch (e) { r = err(e) + ' '; }
    lines.push('CASE worker ' + name + ' | ' + r + b.byteLength);
  });
  setTimeout(function () { lines.forEach(function (l) { console.log(l); }); console.log('CASE worker answers |', String(answers.got)); console.log('CASE end'); }, 1000);
}
var list = [];
['channel', 'self', 'frame'].forEach(function (k) { Object.keys(cases).forEach(function (n) { list.push([k, n]); }); });
function picture() { return createImageBitmap(new ImageData(2, 2)); }
Promise.all([picture(), crypto.subtle.generateKey({ name: 'AES-GCM', length: 128 }, true, ['encrypt']), picture(), picture(), picture()]).then(function (made) {
  bitmap = made[0]; key = made[1]; spares = made.slice(2);
  (function next() { var c = list.shift(); if (!c) { worker(); return; } run(c[0], c[1]); setTimeout(next, 220); })();
});
</script>
EOT

# The three ways to send give the same lines.
: > "$work/want.txt"
for kind in channel self frame; do
	sed "s/^/CASE $kind /" >> "$work/want.txt" <<'EOT'
plain | 0 | [1,2,3,4]
view | 0/0 | v Uint16Array 2 [1,2,3,4,5,6,7,8]
twice | 0 | same true [1,2,3,4]
unlisted | 0 2 | [1,2,3,4] [1,2]
unused | 0 | text
copy | 4 | [1,2,3,4]
options | 0 | [1,2,3,4]
duplicate | DataCloneError 4 | nothing
detached | DataCloneError 0 | nothing
getter | RangeError 4 | nothing
uncloneable | DataCloneError 4 | nothing
port | 0 back | port true 1 [1,2,3,4]
iterable | sentDataCloneError | nothing
iterablebuffer | 0 | [1,2,3,4]
bitmap | 4 2 | bitmap 2x2 [1,2,3,4]
bitmaplisted | 0 0 | bitmap 2x2 [1,2,3,4]
canvas | 0 0 | canvas 3x5 [1,2,3,4]
key | 4 | key secret [1,2,3,4]
stream | 4 false | stream function [1,2,3,4]
keptfunction | DataCloneError 4 | nothing
keptduplicate | DataCloneError 4 | nothing
bigint | 0 | bigint 1 [1,2,3,4]
tagged | 0 | object 7 [1,2,3,4]
emitter | 0 | object 8 [1,2,3,4]
node | DataCloneError 4 | nothing
once | 4 1 | once [1,2,3,4]
EOT
done
cat >> "$work/want.txt" <<'EOT'
CASE worker plain | 0
CASE worker bitmap | 0
CASE worker canvas | DataCloneError 4
CASE worker key | DataCloneError 4
CASE worker stream | DataCloneError 4
CASE worker answers | 4,4
CASE end
EOT

BROWSER_WORKER=1 timeout 120 "$browser" --run --threads --follow=1 --settle-ms=30000 "file://$work/index.html" > "$work/out.txt" 2>&1
grep -a '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
