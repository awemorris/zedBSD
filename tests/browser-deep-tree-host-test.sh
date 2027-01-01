#!/bin/sh
# Checks trees that a script makes deeper node by node: that the time of it
# grows with the number of the nodes and not with their depth, and what a deep
# tree is told of its root: isConnected, the scripts that run when it comes into
# the document, slots, a template's contents, a MutationObserver, adoption, and
# an insertion that would make a cycle.
# Last line: browser-deep-tree-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-deep-tree-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-deep-tree-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/$name.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'HTML'
<!doctype html><body><script>
var ran = '';
function say(n, v) { console.log('LINE ' + n + ' ' + v); }
function deep(top, count) { var c = top, i, d; for (i = 0; i < count; i++) { d = top.ownerDocument.createElement('div'); c.appendChild(d); c = d; } return c; }
function script(at, text) { var s = document.createElement('script'); s.textContent = 'ran += "' + text + '"'; at.appendChild(s); }
function named(f) { try { f(); return 'no'; } catch (e) { return e.name; } }

/* A tree outside the document, which goes in, out, and under another node. */
var a = document.createElement('div'), end = deep(a, 100), mid = end;
for (var i = 0; i < 40; i++) mid = mid.parentNode;
script(end, 'a');
say('out', end.isConnected + ' ' + (end.getRootNode() === a) + ' [' + ran + ']');
document.body.appendChild(a); script(end, 'b');
say('in', end.isConnected + ' ' + (end.getRootNode() === document) + ' [' + ran + ']');
mid.remove(); script(end, 'c');
say('cut', end.isConnected + ' ' + (end.getRootNode() === mid) + ' [' + ran + ']');
deep(a, 60).appendChild(mid); script(end, 'd');
say('back', end.isConnected + ' [' + ran + ']');
a.remove(); deep(end, 50); var b = document.createElement('p'); b.appendChild(a); script(end, 'e');
say('under', end.isConnected + ' ' + (end.getRootNode() === b) + ' [' + ran + ']');

/* A cycle, through the children, a shadow root and a template's contents. */
var host = document.createElement('div'), shadow = host.attachShadow({ mode: 'open' }), inside = deep(shadow, 30);
var mould = document.createElement('template'), within = deep(mould.content, 30), leaf = document.createElement('i');
say('cycle', [named(function () { end.appendChild(a); }), named(function () { leaf.appendChild(leaf); }), named(function () { inside.appendChild(host); }),
    named(function () { within.appendChild(mould); }), named(function () { end.appendChild(leaf); })].join(' '));

/* Scripts and slots in a shadow tree, and the contents of a template. */
ran = ''; script(inside, 'f'); document.body.appendChild(host); script(inside, 'g'); script(within, 'h');
var text = host.appendChild(document.createElement('b')), slot = document.createElement('slot');
deep(inside, 30).appendChild(slot);
say('shadow', inside.isConnected + ' ' + within.isConnected + ' ' + (slot.assignedNodes()[0] === text) + ' [' + ran + ']');
slot.remove(); say('slot', text.assignedSlot === null);
document.body.appendChild(within.appendChild(document.createElement('div'))); script(document.body.lastChild, 'i'); say('template', '[' + ran + ']');

/* The time of ten thousand nodes one below the other against that of as many beside one another, before anything is observed. */
function timed(f) { var t = performance.now(); f(); return performance.now() - t; }
var flat = timed(function () { var t = document.body.appendChild(document.createElement('div')); for (var i = 0; i < 10000; i++) t.appendChild(document.createElement('div')); });
var tall = document.body.appendChild(document.createElement('div')), down = timed(function () { deep(tall, 10000); });
tall.remove();
var apart = timed(function () { deep(document.createElement('div'), 10000); });
console.log('TIME flat ' + flat.toFixed(1) + ' down ' + down.toFixed(1) + ' apart ' + apart.toFixed(1));
say('time', (down < flat * 20) + ' ' + (apart < flat * 20));

/* An observer that comes after the tree, and one whose node goes to another document. */
var seen = new MutationObserver(function () {}), other = document.implementation.createHTMLDocument(''), moved = document.createElement('div');
document.body.appendChild(a); end.appendChild(leaf); seen.observe(a, { childList: true, subtree: true });
deep(end, 20); say('observer', seen.takeRecords().length);
var last = deep(moved, 20); seen.observe(moved, { childList: true, subtree: true });
other.body.appendChild(moved); last.appendChild(other.createElement('u'));
say('adopted', seen.takeRecords().length + ' ' + last.isConnected + ' ' + (last.getRootNode() === other) + ' ' + (last.ownerDocument === other));
document.adoptNode(moved); say('returned', last.isConnected + ' ' + (last.getRootNode() === moved));
</script>
HTML

cat > "$work/want" <<'WANT'
LINE out false true []
LINE in true true [ab]
LINE cut false true [ab]
LINE back true [abcd]
LINE under false true [abcd]
LINE cycle HierarchyRequestError HierarchyRequestError HierarchyRequestError HierarchyRequestError no
LINE shadow true false true [fg]
LINE slot true
LINE template [fgi]
LINE time true true
LINE observer 20
LINE adopted 1 true true true
LINE returned false true
WANT

# The clock of a page is the real one only with the threads.
timeout 120 "$browser" --run --threads "$work/page.html" > "$work/out" 2>&1
grep '^LINE ' "$work/out" > "$work/got"
if diff "$work/want" "$work/got" > "$work/diff"; then
	echo "$name: PASS"
	exit 0
fi
cat "$work/diff"
grep -v '^LINE ' "$work/out" | head -n 5
echo "$name: FAIL ($work)"
exit 1
