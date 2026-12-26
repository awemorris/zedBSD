#!/bin/sh
# Checks selecting and editing in shadow trees: a click, typing, Backspace and
# Shift+ArrowLeft in an edited box of an open and of a closed shadow tree; focus()
# moving between two boxes of one tree; modify() and toString() on text right in
# a shadow root; an edited box of the light tree slotted into a shadow tree; a
# closed tree inside an open one; closed boxes whose content changes while their
# beforeinput is dispatched; and that no node or place of a closed tree reaches a script outside it, through
# getSelection(), getComposedRanges(), the events' targets and paths,
# getTargetRanges(), activeElement and the points of the viewport.
# Last line: browser-selection-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-shadow}
name=browser-selection-shadow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>selection in shadow trees</title>
<style>body{margin:0;font:16px monospace}p{margin:0}.r{display:block;height:30px;line-height:30px}.r2{display:block;height:60px;line-height:30px}</style>
<p class="r" id="s">static text</p><div class="r" id="a"></div><div class="r" id="b"></div><div class="r2" id="c"></div><div class="r" id="d"></div><div class="r" id="l"><div id="lbox" contenteditable slot="x" style="height:30px">light</div></div><div class="r" id="n"></div><div class="r" id="g"></div><div class="r" id="m"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + String(expected) + ', got ' + String(got));
		failed = 1;
	}
}
function box(text, id) {
	return '<div contenteditable id="' + (id || 'e') + '" style="height:30px;line-height:30px">' + text + '</div>';
}
var A = a.attachShadow({ mode: 'open' }), B = b.attachShadow({ mode: 'closed' }), C = c.attachShadow({ mode: 'open' });
var D = d.attachShadow({ mode: 'open' }), L = l.attachShadow({ mode: 'open' });
A.innerHTML = box('hello brave');
B.innerHTML = box('hello brave');
C.innerHTML = box('first host', 'e') + box('second host', 'f');
D.appendChild(document.createTextNode('one two three'));
L.innerHTML = '<slot name="x"></slot>';
var O = n.attachShadow({ mode: 'open' });
O.innerHTML = '<div id="i" style="height:30px"></div>';
var innerHost = O.getElementById('i'), I = innerHost.attachShadow({ mode: 'closed' });
I.innerHTML = box('nested text');
var inI = I.getElementById('e'), heard = null;
O.addEventListener('beforeinput', function (e) {
	heard = e.getTargetRanges().length + ' ' + (e.target === innerHost);
});
var G = g.attachShadow({ mode: 'closed' }), M = m.attachShadow({ mode: 'closed' });
G.innerHTML = box('brave text');
M.innerHTML = box('brave box');
var inG = G.getElementById('e'), inM = M.getElementById('e'), ranged = { g: '', m: '' };
// The boxes change while their beforeinput is dispatched; the hosts still hear it.
inG.addEventListener('beforeinput', function () { inG.textContent = ''; });
inM.addEventListener('beforeinput', function () { inM.remove(); });
[g, m].forEach(function (host) {
	host.addEventListener('beforeinput', function (e) { ranged[host.id] += e.getTargetRanges().length; });
});
var inA = A.getElementById('e'), inB = B.getElementById('e'), first = C.getElementById('e'), second = C.getElementById('f');

function index(node) {
	return Array.prototype.indexOf.call(document.body.childNodes, node);
}
// Whether a node is one of the closed tree's.
function hidden(node) {
	return node === B || node === inB || node === inB.firstChild;
}

// What scripts outside the closed tree hear of its events.
var outer = { selectstart: [], beforeinput: [], input: [], keydown: [], copy: [] };
var saved = null, inner = null;
Object.keys(outer).forEach(function (type) {
	document.addEventListener(type, function (e) {
		var path = e.composedPath(), ranges = e.getTargetRanges ? e.getTargetRanges().length : -1;
		if (e.target === b || path.indexOf(b) >= 0)
			outer[type].push({ target: e.target, clean: !path.some(hidden), ranges: ranges, event: e });
	}, true);
});
inB.addEventListener('beforeinput', function (e) {
	var range = e.getTargetRanges()[0];
	inner = range ? range.startContainer === inB.firstChild : false;
	saved = e;
});

function stepOpen() {
	var sel = A.getSelection(), doc = getSelection();
	check('open-typed-and-erased', inA.textContent, 'hello brave');
	check('open-one-object', A.getSelection(), sel);
	check('open-anchor', sel.anchorNode === inA.firstChild && sel.anchorOffset, 11);
	check('open-focus', sel.focusNode === inA.firstChild && sel.focusOffset, 10);
	check('open-string', sel.toString(), 'e');
	check('open-document-anchor', doc.anchorNode === document.body && doc.anchorOffset, index(a));
	check('open-document-focus', doc.focusNode === document.body && doc.focusOffset, index(a));
	check('open-document-collapsed', doc.isCollapsed, true);
	check('open-document-type', doc.type, 'Range');
	check('open-document-string', doc.toString(), 'e');
	check('open-composed', doc.getComposedRanges({ shadowRoots: [A] })[0].startContainer, inA.firstChild);
}

function stepClosed() {
	var doc = getSelection(), own = B.getSelection(), range, composed, spot, position, i;
	check('closed-typed', inB.textContent, 'hello bravey');
	check('closed-own-string', own.toString(), 'y');
	check('closed-own-anchor', own.anchorNode === inB.firstChild && own.anchorOffset, 12);
	check('closed-document-anchor', doc.anchorNode === document.body && doc.anchorOffset, index(b));
	check('closed-document-focus', doc.focusNode === document.body && doc.focusOffset, index(b));
	check('closed-document-count', doc.rangeCount, 1);
	range = doc.getRangeAt(0);
	check('closed-document-range', range.startContainer === document.body && range.endContainer === document.body && range.collapsed, true);
	composed = doc.getComposedRanges()[0];
	check('closed-composed-start', composed.startContainer === document.body && composed.startOffset, index(b));
	check('closed-composed-end', composed.endContainer === document.body && composed.endOffset, index(b) + 1);
	composed = doc.getComposedRanges(B)[0];
	check('closed-composed-bare-root', composed.startContainer === document.body && composed.startOffset, index(b));
	composed = doc.getComposedRanges({ shadowRoots: [B] })[0];
	check('closed-composed-own', composed.startContainer === inB.firstChild && composed.startOffset, 11);
	try {
		doc.getComposedRanges({ shadowRoots: [document] });
		check('closed-composed-not-a-root', 'no error', 'TypeError');
	} catch (error) {
		check('closed-composed-not-a-root', error.name, 'TypeError');
	}
	check('closed-active', document.activeElement, b);
	check('closed-element-at', document.elementFromPoint(40, 75), b);
	spot = document.caretRangeFromPoint(40, 75);
	check('closed-caret-range', spot.startContainer === document.body && spot.startOffset, index(b));
	position = document.caretPositionFromPoint(40, 75);
	check('closed-caret-position', position.offsetNode === document.body && position.offset, index(b));
	check('closed-selectstart', outer.selectstart.length, 0);
	check('closed-inner-ranges', inner, true);
	check('closed-inner-after', saved.getTargetRanges().length, 0);
	['beforeinput', 'input', 'keydown', 'copy'].forEach(function (type) {
		check('closed-' + type + '-heard', outer[type].length > 0, true);
		for (i = 0; i < outer[type].length; i++) {
			check('closed-' + type + '-target', outer[type][i].target, b);
			check('closed-' + type + '-path', outer[type][i].clean, true);
		}
	});
	check('closed-beforeinput-ranges', outer.beforeinput[0].ranges, 0);
	check('closed-beforeinput-after', outer.beforeinput[0].event.getTargetRanges().length, 0);
}

function stepTwo() {
	var sel = C.getSelection();
	check('two-second', second.textContent, 'zsecond host');
	check('two-first', first.textContent, 'first host');
	check('two-anchor', sel.anchorNode === second.firstChild && sel.anchorOffset, 1);
}

function stepRoot() {
	var sel = D.getSelection();
	sel.collapse(D.firstChild, 0);
	sel.modify('extend', 'forward', 'word');
	check('root-text-anchor', sel.anchorNode === D.firstChild && sel.anchorOffset, 0);
	check('root-text-focus', sel.focusNode === D.firstChild && sel.focusOffset, 3);
	check('root-text-string', sel.toString(), 'one');
	check('root-text-document-string', getSelection().toString(), 'one');
}

function stepAll() {
	var sel = A.getSelection();
	check('box-all', sel.toString(), 'hello brave');
}

function stepLight() {
	var sel = getSelection();
	check('slot-typed', lbox.textContent, 'lightw');
	check('slot-anchor', sel.anchorNode === lbox.firstChild && sel.anchorOffset, 6);
}

function stepNested() {
	var doc = getSelection(), middle = O.getSelection(), composed = doc.getComposedRanges({ shadowRoots: [O] })[0];
	check('nested-typed', inI.textContent, 'nested textz');
	check('nested-inner-anchor', I.getSelection().anchorNode === inI.firstChild && I.getSelection().anchorOffset, 12);
	check('nested-middle-anchor', middle.anchorNode === O && middle.anchorOffset, 0);
	check('nested-middle-collapsed', middle.isCollapsed && middle.rangeCount === 1, true);
	check('nested-document-anchor', doc.anchorNode === document.body && doc.anchorOffset, index(n));
	check('nested-composed-start', composed.startContainer === O && composed.startOffset, 0);
	check('nested-composed-end', composed.endContainer === O && composed.endOffset, 1);
	check('nested-middle-hears', heard, '0 true');
	check('nested-no-selection-outside', A.getSelection().anchorNode, null);
}

function stepChanged() {
	check('changed-content-ranges', ranged.g, '0');
	check('changed-box-removed', inM.parentNode, null);
	check('changed-box-ranges', ranged.m, '0');
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}

var steps = [stepOpen, stepClosed, stepTwo, stepRoot, stepAll, stepLight, stepNested, stepChanged], step = 0;
// A script that throws is a failure, whatever the checks it did not reach would have said.
addEventListener('error', function (e) {
	console.log('FAIL error: ' + e.message);
	failed = 1;
});
function run(index) {
	try {
		steps[index]();
	} catch (error) {
		console.log('FAIL step ' + index + ': ' + error);
		failed = 1;
		if (index === steps.length - 1)
			console.log('DONE FAIL');
	}
}
addEventListener('keydown', function (e) {
	if (!e.ctrlKey)
		return;
	if (e.key === 'e') {
		e.preventDefault();
		first.focus();
		second.focus();
	} else if (e.key === 'q') {
		e.preventDefault();
		run(step++);
	}
}, true);
</script>
HTML

keys='press@40:45,End,x,Backspace,shift+ArrowLeft,ctrl+q'
keys="$keys,press@40:75,End,y,shift+ArrowLeft,ctrl+c,ctrl+q"
keys="$keys,ctrl+e,z,ctrl+q"
keys="$keys,ctrl+q"
keys="$keys,press@40:45,ctrl+a,ctrl+q"
keys="$keys,press@40:195,End,w,ctrl+q"
keys="$keys,press@40:225,End,z,ctrl+q"
keys="$keys,press@40:255,End,z,press@40:285,End,z,ctrl+q"
timeout 60 "$browser" --run --settle-ms=300 --width=480 --height=360 --key="$keys" "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
