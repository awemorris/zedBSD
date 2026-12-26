#!/bin/sh
# Checks postMessage between a page and its sandboxed and data: URL iframes, in
# both directions: the receiver gets copies of the sent values made of its own
# Object, Array, Map and Date (nested and circular ones too), a change after the
# post is not seen, a transferred ArrayBuffer leaves the sender, a transferred
# port talks both ways, messages arrive in order, a function cannot be sent and
# a message for another target origin is not delivered.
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
<!DOCTYPE html><meta charset="utf-8"><body><script>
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
    parent.postMessage(TAG + ' values ' + [d.object instanceof Object, d.array instanceof Array, d.map instanceof Map,
      d.date instanceof Date, d.map.get('k').n === 1, d.object.deep.list[1] === 2, d.self === d,
      d.buffer.byteLength === 4, new Uint8Array(d.buffer)[0] === 7, d.object.mark === 'before'].join(','), '*');
    buffer = new ArrayBuffer(3);
    reply = { kind: 'reply', tag: TAG, array: [1, [2]], map: new Map([[1, 2]]), date: new Date(0), object: { mark: 'before' }, buffer: buffer };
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
    d.object.mark === 'before', d.self === d, d.buffer.byteLength === 3].join(','));
});
function send(w, tag) {
  var buffer = new ArrayBuffer(4), values, channel;
  new Uint8Array(buffer)[0] = 7;
  values = { object: { deep: { list: [1, 2] }, mark: 'before' }, array: [1], map: new Map([['k', { n: 1 }]]), date: new Date(0), buffer: buffer };
  values.self = values;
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
	want="${want}${tag} detached 0; ${tag} detached-parent 0; ${tag} function DataCloneError; ${tag} order 1,2,3; ${tag} port echo hi; "
	want="${want}${tag} reply true,true,true,true,true,true,true; ${tag} values true,true,true,true,true,true,true,true,true,true; "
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
