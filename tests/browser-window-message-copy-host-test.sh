#!/bin/sh
# Checks postMessage between a page and its sandboxed and data: URL iframes, in
# both directions: the receiver gets copies of the sent values made of its own
# Object, Array, Map, Date, Blob, File and ImageData (nested and circular ones
# too, and one Blob named twice is one Blob), a change after the post is not seen, a transferred ArrayBuffer leaves the sender, a transferred
# port talks both ways, messages arrive in order, a function cannot be sent and
# a message for another target origin is not delivered. Values made in a
# same-origin frame (Map, Set, typed arrays, DataView, Error, Blob) and a
# subclass of Uint8Array arrive as their kinds.
# Last line: browser-window-message-copy-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-window-message-copy-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-window-message-copy.XXXXXX") || exit 1
fi
name=browser-window-message-copy-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><body><iframe id="other"></iframe><script>
var lines = [];
function log(line) { lines.push(line); }
// The frames' script; TAG names the frame.
var child = `
  var numbers = [];
  onmessage = function (e) {
    var d = e.data, p, buffer, reply;
    if (d === 'port') {
      p = e.ports[0];
      p.onmessage = function (m) { p.postMessage('echo ' + m.data); };
      return;
    }
    if (typeof d === 'number') {
      numbers.push(d);
      if (numbers.length === 3) parent.postMessage(TAG + ' order ' + numbers.join(','), '*');
      return;
    }
    if (typeof d === 'string') { parent.postMessage(TAG + ' string ' + d, '*'); return; }
    Promise.all([d.blob.arrayBuffer(), d.file.arrayBuffer()]).then(function (read) {
      parent.postMessage(TAG + ' files ' + [d.blob instanceof Blob, d.blob.type === 'text/x-a', new Uint8Array(read[0]).join(' ') === '97 98 200',
        d.again === d.blob, d.file instanceof File, d.file.name === 'n.txt', d.file.type === 'text/plain', d.file.lastModified === 1234,
        new Uint8Array(read[1]).join(' ') === '120 121 122', d.image instanceof ImageData, d.image.width === 1, d.image.height === 2,
        d.image.colorSpace === 'srgb', d.image.data instanceof Uint8ClampedArray, d.image.data.join(' ') === '1 2 3 4 5 6 7 8'].join(','), '*');
    });
    var o = d.other;
    parent.postMessage(TAG + ' kinds ' + [o.map instanceof Map && o.map.get(1) === 2, o.set instanceof Set && o.set.has(3),
      o.bytes instanceof Uint8Array && o.bytes.join(' ') === '4 5', o.view instanceof DataView && o.view.getUint8(1) === 7,
      o.error instanceof RangeError && o.error.message === 'r', o.blob instanceof Blob && o.blob.size === 2,
      d.sub instanceof Uint8Array && d.sub.join(' ') === '8 9'].join(','), '*');
    parent.postMessage(TAG + ' values ' + [d.object instanceof Object, d.array instanceof Array, d.map instanceof Map,
      d.date instanceof Date, d.map.get('k').n === 1, d.object.deep.list[1] === 2, d.self === d,
      d.buffer.byteLength === 4, new Uint8Array(d.buffer)[0] === 7, d.object.mark === 'before'].join(','), '*');
    buffer = new ArrayBuffer(3);
    reply = { kind: 'reply', tag: TAG, array: [1, [2]], map: new Map([[1, 2]]), date: new Date(0), object: { mark: 'before' }, buffer: buffer,
      blob: new Blob(['r'], { type: 'a/b' }) };
    reply.self = reply;
    parent.postMessage(reply, '*', [buffer]);
    reply.object.mark = 'after';
    parent.postMessage(TAG + ' detached ' + buffer.byteLength, '*');
  };
`;
addEventListener('message', function (e) {
  var d = e.data;
  if (typeof d === 'string') { log(d); return; }
  log(d.tag + ' reply ' + [d.array instanceof Array, d.array[1] instanceof Array, d.map instanceof Map, d.date instanceof Date,
    d.object.mark === 'before', d.self === d, d.buffer.byteLength === 3, d.blob instanceof Blob, d.blob.size === 1, d.blob.type === 'a/b'].join(','));
});
function send(w, tag) {
  var buffer = new ArrayBuffer(4), values, channel;
  new Uint8Array(buffer)[0] = 7;
  values = { object: { deep: { list: [1, 2] }, mark: 'before' }, array: [1], map: new Map([['k', { n: 1 }]]), date: new Date(0), buffer: buffer };
  values.self = values;
  values.blob = new Blob(['ab', new Uint8Array([200])], { type: 'text/x-a' });
  values.again = values.blob;
  var other = document.getElementById('other').contentWindow;
  var view = new other.Uint8Array([6, 7]);
  values.other = { map: new other.Map([[1, 2]]), set: new other.Set([3]), bytes: new other.Uint8Array([4, 5]),
    view: new other.DataView(view.buffer), error: new other.RangeError('r'), blob: new other.Blob(['ab']) };
  class Buffer extends Uint8Array {}
  values.sub = new Buffer([8, 9]);
  values.file = new File(['xyz'], 'n.txt', { type: 'text/plain', lastModified: 1234 });
  values.image = new ImageData(new Uint8ClampedArray([1, 2, 3, 4, 5, 6, 7, 8]), 1, 2);
  w.postMessage(values, '*', [buffer]);
  values.object.mark = 'after';
  log(tag + ' detached-parent ' + buffer.byteLength);
  try { w.postMessage(function () {}, '*'); log(tag + ' function sent'); }
  catch (error) { log(tag + ' function ' + error.name); }
  w.postMessage('nope', 'https://other.example');
  channel = new MessageChannel();
  channel.port1.onmessage = function (m) { log(tag + ' port ' + m.data); };
  w.postMessage('port', '*', [channel.port2]);
  channel.port1.postMessage('hi');
  w.postMessage(1, '*');
  w.postMessage(2, '*');
  w.postMessage(3, '*');
}
['sandbox', 'data'].forEach(function (tag) {
  var frame = document.createElement('iframe');
  var page = '<script>var TAG = "' + tag + '";' + child + '<\/script>';
  if (tag === 'data') {
    frame.src = 'data:text/html,' + encodeURIComponent(page);
  } else {
    frame.setAttribute('sandbox', 'allow-scripts');
    frame.srcdoc = page;
  }
  frame.onload = function () { send(frame.contentWindow, tag); };
  document.body.append(frame);
});
setTimeout(function () {
  lines.sort();
  console.log('RES ' + lines.join('; '));
}, 1500);
</script>
HTML

want='RES '
for tag in data sandbox; do
	want="${want}${tag} detached 0; ${tag} detached-parent 0; ${tag} files true,true,true,true,true,true,true,true,true,true,true,true,true,true,true; "
	want="${want}${tag} function DataCloneError; ${tag} kinds true,true,true,true,true,true,true; ${tag} order 1,2,3; ${tag} port echo hi; "
	want="${want}${tag} reply true,true,true,true,true,true,true,true,true,true; ${tag} values true,true,true,true,true,true,true,true,true,true; "
done
want=${want%; }

out=$(timeout 30 "$browser" --run --threads --settle-ms=3000 "$work/page.html" 2>&1)
status=$?
if [ "$status" -eq 0 ] && printf '%s\n' "$out" | grep -qxF "$want"; then
	echo "$name: PASS"
	exit 0
fi
printf 'WANT: %s\n%s\n' "$want" "$out"
echo "$name: FAIL"
exit 1
