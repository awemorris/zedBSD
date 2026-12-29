#!/bin/sh
# Checks what a structured clone keeps of an Error (its own cause), a resizable
# ArrayBuffer (its maxByteLength) and a FileList (its Files), and what the
# DataCloneError of a value that cannot be cloned says, in structuredClone, in a
# MessagePort's message with a transfer and in a Worker's message both ways.
# Last line: browser-clone-kinds-message-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clone-kinds-message-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-clone-kinds-message}
name=browser-clone-kinds-message-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/index.html" <<'EOT2'
<!doctype html><meta charset=utf-8><body><input type=file multiple><script>
var keep = setInterval(function () { }, 50), input = document.querySelector('input'), files = new DataTransfer(), left = 2;
files.items.add(new File(['abc'], 'a.txt', { type: 'text/x-a', lastModified: 5 }));
files.items.add(new File(['de'], 'b.txt'));
input.files = files.files;
function make() {
  var e = new RangeError('r', { cause: { deep: [1] } }), b = new ArrayBuffer(4, { maxByteLength: 9 });
  new Uint8Array(b)[1] = 7;
  e.cause.self = e;
  return { e: e, plain: new Error('p'), none: new Error('n', { cause: undefined }), b: b, v: new Uint8Array(b, 1, 2), fixed: new ArrayBuffer(3), l: input.files, again: input.files, moved: new ArrayBuffer(2) };
}
async function show(kind, d) {
  var c = Object.getOwnPropertyDescriptor(d.e, 'cause');
  console.log('CASE', kind, 'error', d.e instanceof RangeError, d.e.cause.deep[0], d.e.cause.self === d.e, c.enumerable, c.writable, 'cause' in d.plain, 'cause' in d.none, d.none.cause);
  console.log('CASE', kind, 'buffer', d.b.resizable, d.b.byteLength, d.b.maxByteLength, d.v[0], d.v.buffer === d.b, d.fixed.resizable, d.fixed.maxByteLength, d.moved.byteLength);
  d.b.resize(9);
  console.log('CASE', kind, 'resized', new Uint8Array(d.b).join());
  console.log('CASE', kind, 'files', d.l instanceof FileList, d.l.length, d.l[0].name, d.l[0].type, d.l[0].lastModified, await d.l[0].text(), d.l.item(1).name, d.l === d.again);
}
function said(send) { try { send(); return 'nothing'; } catch (e) { return e.name + ': ' + e.message; } }
var refused = [function () { }, Symbol(), new MessageChannel(), new Response()];
(async function () {
  var c = new MessageChannel(), w, v = make();
  await show('clone', structuredClone(v, { transfer: [v.moved] }));
  refused.forEach(function (r) { console.log('CASE clone', said(function () { structuredClone(r); })); });
  await new Promise(function (next) {
    c.port2.onmessage = function (e) { show('port', e.data).then(next); };
    v = make(); c.port1.postMessage(v, [v.moved]);
  });
  refused.forEach(function (r) { var b = new ArrayBuffer(1); console.log('CASE port', said(function () { c.port1.postMessage(r, [b]); }), b.byteLength); });
  w = new Worker(URL.createObjectURL(new Blob(['onmessage = function (e) { postMessage(e.data, [e.data.moved]); };'])));
  await new Promise(function (next) {
    w.onmessage = function (e) { show('worker', e.data).then(next); };
    v = make(); w.postMessage(v, [v.moved]);
  });
  refused.forEach(function (r) { console.log('CASE worker', said(function () { w.postMessage(r); })); });
  console.log('CASE end'); w.terminate(); clearInterval(keep);
})();
</script>
EOT2

: > "$work/want.txt"
for kind in clone:structuredClone:Window: port:postMessage:MessagePort:' 1' worker:postMessage:Worker:; do
	k=${kind%%:*}; rest=${kind#*:}; m=${rest%%:*}; rest=${rest#*:}; i=${rest%%:*}; t=${rest#*:}
	pre="DataCloneError: Failed to execute '$m' on '$i':"
	cat >> "$work/want.txt" <<EOT2
CASE $k error true 1 true false true false true undefined
CASE $k buffer true 4 9 7 true false 3 2
CASE $k resized 0,7,0,0,0,0,0,0,0
CASE $k files true 2 a.txt text/x-a 5 abc b.txt true
CASE $k $pre function () { } could not be cloned.$t
CASE $k $pre Symbol() could not be cloned.$t
CASE $k $pre MessageChannel object could not be cloned.$t
CASE $k $pre Response object could not be cloned.$t
EOT2
done
echo 'CASE end' >> "$work/want.txt"

BROWSER_WORKER=1 timeout 60 "$browser" --run --threads --follow=1 --settle-ms=10000 "file://$work/index.html" > "$work/out.txt" 2>&1
grep -a '^CASE' "$work/out.txt" > "$work/got.txt"
if diff "$work/want.txt" "$work/got.txt"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
