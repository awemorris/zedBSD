#!/bin/sh
# Checks the bytes a message carries: ArrayBuffers of 0 bytes to 64 MiB, copied
# and transferred, to a Worker, a frame of another origin, a MessageChannel and
# a port a Worker holds; views of one buffer; the bytes of a Blob, a File, an
# ImageData and a DataView; a write that throws halfway; a message written while
# another is being written; history.state read again and again; and a page
# whose Array.prototype swallows what is stored in it.  Where GNU time is at
# /usr/bin/time, the memory the failing writes leave behind is bounded too.
# Last line: browser-message-bytes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-message-bytes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-message-bytes}
name=browser-message-bytes-host-test
failed=0
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# The other side of each target, and the targets, shared by the pages.
cat > "$work/common.js" <<'EOT2'
var keep = setInterval(function () { }, 50);
var RECEIVER = [
  'function sum(u) { var s = 0, i, n = u.length; for (i = 0; i < n; i++) s += u[i]; return s; }',
  'function answer(d, reply) {',
  '  if (d.kind === "sum") reply({ id: d.id, len: d.b.byteLength, sum: sum(new Uint8Array(d.b)) });',
  '  else if (d.kind === "views") reply({ id: d.id, got: [d.u.buffer === d.b, d.w.buffer === d.b, d.u.byteOffset, d.w.byteOffset, d.w.length, d.w[0], d.w[1], Array.from(d.u).join()].join("|") });',
  '  else if (d.kind === "multi") reply({ id: d.id, got: Object.keys(d).filter(function (k) { return d[k] instanceof ArrayBuffer; }).map(function (k) { return k + ":" + d[k].byteLength + ":" + sum(new Uint8Array(d[k])); }).join(" ") });',
  '  else if (d.kind === "kinds") Promise.all([d.bl.arrayBuffer(), d.fl.text()]).then(function (r) { reply({ id: d.id, got: [d.bl.type, Array.from(new Uint8Array(r[0])).join(), d.fl.name, d.fl.lastModified, r[1], d.im.width, d.im.height, Array.from(d.im.data).join(), d.dv.byteOffset, d.dv.byteLength, d.dv.getUint8(0), d.dv.getUint8(1)].join("|") }); });',
  '}'
].join('\n');
var waiting = {}, next = 0;
function got(d) { var f = waiting[d.id]; delete waiting[d.id]; if (f) f(d); }
function wait(id) { return new Promise(function (r) { waiting[id] = r; }); }
function url(source) { return URL.createObjectURL(new Blob([source])); }
async function makeTargets() {
  var w = new Worker(url(RECEIVER + '\nonmessage = function (e) { answer(e.data, function (r) { postMessage(r); }); };'));
  w.onmessage = function (e) { got(e.data); };
  var f = document.createElement('iframe');
  f.sandbox = 'allow-scripts';
  f.srcdoc = '<script>' + RECEIVER + '\nonmessage = function (e) { answer(e.data, function (r) { parent.postMessage(r, "*"); }); }; parent.postMessage("ready", "*");<\/script>';
  var ready = new Promise(function (r) { onmessage = function (e) { if (e.data === 'ready') r(); else got(e.data); }; });
  document.body.appendChild(f);
  await ready;
  var c = new MessageChannel();
  c.port2.onmessage = function (e) { new Function(RECEIVER + '\nreturn answer;')()(e.data, function (r) { c.port2.postMessage(r); }); };
  c.port1.onmessage = function (e) { got(e.data); };
  var p = new MessageChannel();
  var h = new Worker(url(RECEIVER + '\nonmessage = function (e) { var port = e.data; port.onmessage = function (e2) { answer(e2.data, function (r) { port.postMessage(r); }); }; };'));
  h.postMessage(p.port2, [p.port2]);
  p.port1.onmessage = function (e) { got(e.data); };
  return {
    worker: function (m, t) { w.postMessage(m, t); },
    frame: function (m, t) { f.contentWindow.postMessage(m, '*', t); },
    channel: function (m, t) { c.port1.postMessage(m, t); },
    port: function (m, t) { p.port1.postMessage(m, t); },
    end: function () { w.terminate(); h.terminate(); clearInterval(keep); }
  };
}
function pattern(n) {
  var b = new ArrayBuffer(n), u = new Uint8Array(b), i;
  for (i = 0; i < n && i < 256; i++) u[i] = i * 7;
  for (i = 256; i < n; i *= 2) u.copyWithin(i, 0, i);
  return b;
}
function full(n, v) { var b = new ArrayBuffer(n); new Uint8Array(b).fill(v); return b; }
EOT2

# Bytes of every size to every target, views, other kinds, nesting, history.
cat > "$work/index.html" <<'EOT2'
<!doctype html><meta charset=utf-8><body><script src=common.js></script><script>
(async function () {
  var t = await makeTargets(), names = ['worker', 'frame', 'channel', 'port'], i, j, m, n;
  var sizes = [0, 1, 1 << 20, 64 << 20];
  for (i = 0; i < names.length; i++) {
    for (j = 0; j < sizes.length; j++) {
      for (m = 0; m < 2; m++) {
        var b = pattern(sizes[j]), id = 's' + next++, r = wait(id);
        t[names[i]]({ kind: 'sum', id: id, b: b }, m ? [b] : []);
        var left = b.byteLength, a = await r;
        console.log('CASE size', names[i], sizes[j], m ? 'transfer' : 'copy', a.len, a.sum, left);
      }
    }
  }
  for (i = 0; i < names.length; i++) {
    for (m = 0; m < 2; m++) {
      var vb = new ArrayBuffer(16), vu = new Uint8Array(vb, 0), vw, k, vr;
      for (k = 0; k < 16; k++) vu[k] = k;
      vw = new Uint16Array(vb, 4, 2);
      id = 'v' + next++; vr = wait(id);
      t[names[i]]({ kind: 'views', id: id, b: vb, u: vu, w: vw }, m ? [vb] : []);
      console.log('CASE views', names[i], m ? 'transfer' : 'copy', (await vr).got, vb.byteLength, vu.length);
    }
  }
  for (i = 0; i < names.length; i++) {
    id = 'k' + next++; r = wait(id);
    t[names[i]]({ kind: 'kinds', id: id, bl: new Blob([new Uint8Array([1, 2, 3])], { type: 'a/b' }),
      fl: new File(['hi'], 'n.txt', { lastModified: 7 }), im: new ImageData(new Uint8ClampedArray([1, 2, 3, 4]), 1, 1),
      dv: new DataView(new Uint8Array([9, 8, 7]).buffer, 1, 2) }, []);
    console.log('CASE kinds', names[i], (await r).got);
  }
  // A getter sends a message of its own while the outer one is written.
  for (i = 0; i < names.length; i++) {
    var outer = 'o' + next++, inner = 'i' + next++, ro = wait(outer), ri = wait(inner);
    var ba = full(1000, 1), bb = full(500, 3), bc = full(300, 7), send = t[names[i]];
    send({ kind: 'multi', id: outer, a: ba, get b() { send({ kind: 'multi', id: inner, z: bb }, [bb]); return 'x'; }, c: bc }, [ba]);
    var li = (await ri).got, lo = (await ro).got;
    console.log('CASE nested', names[i], li, '/', lo, ba.byteLength, bb.byteLength, bc.byteLength);
  }
  history.replaceState({ b: new Uint8Array([1, 2, 3]).buffer }, '');
  for (i = 0; i < 3; i++) console.log('CASE history read', new Uint8Array(history.state.b).join(), history.state.b.byteLength);
  history.pushState(null, '');
  for (i = 0; i < 3; i++) {
    await new Promise(function (r) { onpopstate = r; history.back(); });
    console.log('CASE history back', new Uint8Array(history.state.b).join());
    await new Promise(function (r) { onpopstate = r; history.forward(); });
  }
  console.log('CASE end'); t.end();
})();
</script>
EOT2

: > "$work/want.txt"
for t in worker frame channel port; do
	cat >> "$work/want.txt" <<EOT2
CASE size $t 0 copy 0 0 0
CASE size $t 0 transfer 0 0 0
CASE size $t 1 copy 1 0 1
CASE size $t 1 transfer 1 0 0
CASE size $t 1048576 copy 1048576 133693440 1048576
CASE size $t 1048576 transfer 1048576 133693440 0
CASE size $t 67108864 copy 67108864 8556380160 67108864
CASE size $t 67108864 transfer 67108864 8556380160 0
EOT2
done
for t in worker frame channel port; do
	v='true|true|0|4|2|1284|1798|0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15'
	cat >> "$work/want.txt" <<EOT2
CASE views $t copy $v 16 16
CASE views $t transfer $v 0 0
EOT2
done
for t in worker frame channel port; do
	echo "CASE kinds $t a/b|1,2,3|n.txt|7|hi|1|1|1,2,3,4|1|2|8|7" >> "$work/want.txt"
done
for t in worker frame channel port; do
	echo "CASE nested $t z:500:1500 / a:1000:1000 c:300:2100 0 0 300" >> "$work/want.txt"
done
cat >> "$work/want.txt" <<'EOT2'
CASE history read 1,2,3 3
CASE history read 1,2,3 3
CASE history read 1,2,3 3
CASE history back 1,2,3
CASE history back 1,2,3
CASE history back 1,2,3
CASE end
EOT2

BROWSER_WORKER=1 timeout 200 "$browser" --run --threads --follow=1 --settle-ms=60000 "file://$work/index.html" > "$work/out.txt" 2>&1
grep -a '^CASE' "$work/out.txt" > "$work/got.txt"
diff "$work/want.txt" "$work/got.txt" || failed=1

# A write that throws halfway, 200 times for each target: the buffer stays, and the copies are freed.
cat > "$work/throw.html" <<'EOT2'
<!doctype html><meta charset=utf-8><body><script src=common.js></script><script>
(async function () {
  var t = await makeTargets(), names = ['worker', 'frame', 'channel', 'port'], i, k;
  for (i = 0; i < names.length; i++) {
    var b = pattern(1 << 20), right = 0;
    for (k = 0; k < 100; k++) {
      try { t[names[i]]([b, function () { }], [b]); } catch (e) { if (e.name === 'DataCloneError' && b.byteLength === 1 << 20) right++; }
      try { t[names[i]]({ a: b, get b() { throw 1; } }, [b]); } catch (e) { if (e === 1 && b.byteLength === 1 << 20) right++; }
    }
    var id = 't' + next++, r = wait(id);
    t[names[i]]({ kind: 'sum', id: id, b: b }, [b]);
    console.log('CASE throw', names[i], right, (await r).sum, b.byteLength);
  }
  console.log('CASE end'); t.end();
})();
</script>
EOT2

# A page whose Array.prototype swallows what is stored: each send goes or says DataCloneError, and nothing is left behind.
cat > "$work/setters.html" <<'EOT2'
<!doctype html><meta charset=utf-8><body><script src=common.js></script><script>
(async function () {
  var t = await makeTargets(), names = ['worker', 'frame', 'channel', 'port'], i, k, ended = 0, other = 0;
  for (i = 0; i <= 20; i++) Object.defineProperty(Array.prototype, i, { set: function () { }, configurable: true });
  for (k = 0; k < 100; k++) {
    var b = pattern(1 << 20);
    try { t[names[k % 4]]({ kind: 'sum', id: 'x' + k, b: b }, k % 8 < 4 ? [] : [b]); ended++; }
    catch (e) { if (e.name === 'DataCloneError') ended++; else other++; }
  }
  for (i = 0; i <= 20; i++) delete Array.prototype[i];
  console.log('CASE setters', ended, other);
  for (i = 0; i < names.length; i++) {
    var c = pattern(1 << 20), id = 'y' + next++, r = wait(id);
    t[names[i]]({ kind: 'sum', id: id, b: c }, [c]);
    console.log('CASE after', names[i], (await r).sum, c.byteLength);
  }
  console.log('CASE end'); t.end();
})();
</script>
EOT2

{
	for t in worker frame channel port; do echo "CASE throw $t 200 133693440 0"; done
	echo 'CASE end'
} > "$work/want-throw.txt"
{
	echo 'CASE setters 100 0'
	for t in worker frame channel port; do echo "CASE after $t 133693440 0"; done
	echo 'CASE end'
} > "$work/want-setters.txt"

# Each page with the bound of the most memory it may use, in kB.
for page in throw setters; do
	if [ -x /usr/bin/time ]; then
		BROWSER_WORKER=1 timeout 200 /usr/bin/time -o "$work/$page.time" -f '%M' "$browser" --run --threads --follow=1 --settle-ms=60000 "file://$work/$page.html" > "$work/$page.txt" 2>&1 || failed=1
		rss=$(tail -n 1 "$work/$page.time")
		echo "$name: $page most memory ${rss} kB"
		[ "$rss" -le 204800 ] || { echo "$name: $page uses more than 204800 kB"; failed=1; }
	else
		BROWSER_WORKER=1 timeout 200 "$browser" --run --threads --follow=1 --settle-ms=60000 "file://$work/$page.html" > "$work/$page.txt" 2>&1 || failed=1
	fi
	grep -a '^CASE' "$work/$page.txt" > "$work/got-$page.txt"
	diff "$work/want-$page.txt" "$work/got-$page.txt" || failed=1
done

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
