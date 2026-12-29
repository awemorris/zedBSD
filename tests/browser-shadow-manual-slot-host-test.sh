#!/bin/sh
# Checks manual slot assignment: slot.assign() shows the nodes in the order it was given them, a node is in one slot at a
# time, only children of the host are shown, the layout, the events' path, slotchange and the tab order follow changes,
# and a declarative shadow root may ask for it.
# Last line: browser-shadow-manual-slot-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-shadow-manual-slot-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-shadow-manual-slot-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-shadow-manual-slot.XXXXXX")}
mkdir -p "$work" || exit 1
failed=0

# run NAME STEPS: the page $work/NAME.html is driven by STEPS, and the lines "@ ..." it writes are $work/NAME.expected.
run() {
	timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 --steps="$2" "$work/$1.html" 2>&1 |
	    grep '^@ ' > "$work/$1.out"
	if diff "$work/$1.expected" "$work/$1.out"; then
		echo "PASS $1"
	else
		echo "FAIL $1"
		failed=1
	fi
}

cat > "$work/assign.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<style>body{margin:0;font:16px/20px sans-serif}u,b{display:block;height:20px}</style>
<div id=host><u id=u1>one</u><u id=u2>two</u><u id=u3>three</u></div><b id=m>outside</b>
<script>
function T(k, v) { console.log('@ ' + k + ' = ' + v); }
function ids(a) { return Array.prototype.map.call(a, function (n) { return n.id || n.nodeName + '(' + n.data + ')'; }).join(','); }
var sr = host.attachShadow({ mode: 'open', slotAssignment: 'manual' });
sr.innerHTML = '<div id=w><slot id=s1>fallback</slot><slot id=s2></slot></div>';
var s1 = sr.getElementById('s1'), s2 = sr.getElementById('s2'), changes = 0;
var u1 = host.children[0], u2 = host.children[1], u3 = host.children[2], m = document.getElementById('m');
s1.addEventListener('slotchange', function () { changes++; });
T('mode', sr.slotAssignment);
T('none', '[' + ids(s1.assignedNodes()) + '] ' + u1.assignedSlot + ' ' + u1.getClientRects().length);
T('flatten', ids(s1.assignedNodes({ flatten: true })));
s1.assign(u3, u1);
T('order', ids(s1.assignedNodes()) + ' ' + (u3.getBoundingClientRect().top < u1.getBoundingClientRect().top) + ' ' + u2.getClientRects().length);
T('slot of', u1.assignedSlot.id + ' ' + u2.assignedSlot);
var path = [];
u1.addEventListener('ping', function (e) { path = e.composedPath().map(function (n) { return n.id || n.nodeName || 'window'; }); });
u1.dispatchEvent(new Event('ping', { bubbles: true, composed: true }));
T('path', path.join(','));
setTimeout(function () {
  T('slotchange', changes);
  s2.assign(u1);
  T('move', ids(s1.assignedNodes()) + ' ' + ids(s2.assignedNodes()) + ' ' + u1.assignedSlot.id);
  s2.assign(u1, m, u1, u2);
  T('other', ids(s2.assignedNodes()) + ' ' + m.assignedSlot + ' ' + m.getClientRects().length);
  T('other rects', u2.getClientRects().length + ' ' + (u1.getBoundingClientRect().top < u2.getBoundingClientRect().top));
  u3.remove();
  T('removed', '[' + ids(s1.assignedNodes()) + '] ' + ids(s1.assignedNodes({ flatten: true })));
  host.appendChild(u3);
  T('added back', ids(s1.assignedNodes()) + ' ' + (u3.getBoundingClientRect().top < u1.getBoundingClientRect().top));
  host.appendChild(m);
  T('became child', ids(s2.assignedNodes()) + ' ' + m.getClientRects().length + ' ' + (u1.getBoundingClientRect().top < m.getBoundingClientRect().top) + ' ' + (m.getBoundingClientRect().top < u2.getBoundingClientRect().top));
  var t = document.createTextNode('tx');
  host.appendChild(t);
  s1.assign(t);
  T('text', ids(s1.assignedNodes()) + ' ' + t.assignedSlot.id + ' ' + u3.getClientRects().length);
  s1.assign();
  T('empty', '[' + ids(s1.assignedNodes()) + '] ' + t.assignedSlot);
  try { s1.assign(u1, 3); } catch (e) { T('bad', e.name); }
  T('bad kept', ids(s2.assignedNodes()));
  try { document.createElement('div').attachShadow({ mode: 'open', slotAssignment: 'x' }); } catch (e) { T('enum', e.name); }
  var named = document.createElement('div');
  named.innerHTML = '<i id=n1></i>';
  var nsr = named.attachShadow({ mode: 'open' });
  nsr.innerHTML = '<slot id=ns name=other></slot>';
  nsr.firstChild.assign(named.firstChild);
  T('named', nsr.slotAssignment + ' [' + ids(nsr.firstChild.assignedNodes()) + '] ' + named.firstChild.assignedSlot);
  setTimeout(function () { T('slotchange after', changes); }, 0);
}, 0);
</script>
PAGE
cat > "$work/assign.expected" <<'EXPECTED'
@ mode = manual
@ none = [] null 0
@ flatten = #text(fallback)
@ order = u3,u1 true 0
@ slot of = s1 null
@ path = u1,s1,w,#document-fragment,host,BODY,HTML,#document,window
@ slotchange = 1
@ move = u3 u1 s2
@ other = u1,u2 null 1
@ other rects = 1 true
@ removed = [] #text(fallback)
@ added back = u3 true
@ became child = u1,m,u2 1 true true
@ text = #text(tx) s1 0
@ empty = [] null
@ bad = TypeError
@ bad kept = u1,m,u2
@ enum = TypeError
@ named = named [] null
@ slotchange after = 2
EXPECTED

cat > "$work/declarative.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=host><template shadowrootmode=open shadowrootslotassignment=Manual><slot id=s></slot></template><i id=c></i></div>
<div id=other><template shadowrootmode=open shadowrootslotassignment=bogus><slot></slot></template><i id=d></i></div>
<script>
var s = host.shadowRoot.getElementById('s');
console.log('@ declarative = ' + host.shadowRoot.slotAssignment + ' ' + c.assignedSlot + ' ' + other.shadowRoot.slotAssignment);
s.assign(c);
console.log('@ assigned = ' + (c.assignedSlot === s));
</script>
PAGE
cat > "$work/declarative.expected" <<'EXPECTED'
@ declarative = manual null named
@ assigned = true
EXPECTED

cat > "$work/tab.html" <<'PAGE'
<!doctype html><meta charset=utf-8>
<div id=host><button id=b1>1</button><button id=b2>2</button><button id=b3>3</button></div>
<script>
var sr = host.attachShadow({ mode: 'open', slotAssignment: 'manual' });
sr.innerHTML = '<slot></slot>';
sr.firstChild.assign(b3, b1);
document.addEventListener('focusin', function (e) { console.log('@ focus ' + e.target.id); });
</script>
PAGE
cat > "$work/tab.expected" <<'EXPECTED'
@ focus b3
@ focus b1
EXPECTED

run assign 'key:z'
run declarative 'key:z'
run tab 'key:Tab;key:Tab'

if [ "$failed" = 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
