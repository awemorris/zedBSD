#!/bin/sh
# Checks the setters of HTMLElement.outerText and innerText: a <br> for each line break, the text joined to the Text
# nodes next to what was replaced, one empty Text node joined for a replacement of nothing, the error for an element
# without a parent, and what a MutationObserver, custom elements and live ranges see of the change.  Last line: browser-outer-text-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-outer-text-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-outer-text.XXXXXX")}
name=browser-outer-text-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>outerText and innerText setters</title>
<div id="root"></div>
<script>
var failed = 0;
function check(label, html, property, value, expected, nodes) {
	root.innerHTML = html;
	var target = root.querySelector('b');
	target[property] = value;
	var box = property === 'outerText' ? root : target;
	var got = box.innerHTML + ' ' + box.childNodes.length;
	if (got === expected + ' ' + nodes) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + JSON.stringify(got));
		failed = 1;
	}
}
check('lines', 'one<b>two</b>three', 'outerText', 'new\r\nline', 'onenew<br>linethree', 3);
check('nothing', 'one<b>two</b>three', 'outerText', '', 'onethree', 1);
check('null', 'one<b>two</b>three', 'outerText', null, 'onethree', 1);
check('break-only', 'one<b>two</b>three', 'outerText', '\n', 'one<br>three', 3);
check('alone', '<b>two</b>', 'outerText', 'a\n\rb\r', 'a<br><br>b<br>', 5);
check('elements-around', '<i>x</i><b>two</b><i>y</i>', 'outerText', 'z', '<i>x</i>z<i>y</i>', 3);
check('comment-before', 'a<!--c--><b>two</b>d', 'outerText', 'q', 'a<!--c-->qd', 3);
check('inner-lines', '<b>two</b>', 'innerText', 'a\rb\nc', 'a<br>b<br>c', 5);
check('inner-number', '<b>two</b>', 'innerText', 5, '5', 1);
check('inner-null', '<b>two</b>', 'innerText', null, '', 0);
var error = '';
try {
	document.createElement('b').outerText = 'x';
} catch (e) {
	error = e.name;
}
if (error !== 'NoModificationAllowedError') {
	console.log('FAIL no-parent: ' + JSON.stringify(error));
	failed = 1;
}
// What watches the tree sees the standard's steps: records, a custom element's callbacks, and live ranges.
function equal(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + JSON.stringify(got));
		failed = 1;
	}
}
function records(property, value) {
	root.innerHTML = 'one<b>two</b>three';
	var observer = new MutationObserver(function () {});
	observer.observe(root, { childList: true, characterData: true, subtree: true });
	var target = root.querySelector('b');
	target[property] = value;
	var list = observer.takeRecords().map(function (r) {
		return r.type === 'childList' ? '+' + r.addedNodes.length + '-' + r.removedNodes.length : 'data';
	});
	observer.disconnect();
	return list.join(' ');
}
equal('records-lines', records('outerText', 'new\nline'), '+3-1 data +0-1 data +0-1');
equal('records-nothing', records('outerText', ''), '+1-1 data +0-1 data +0-1');
equal('records-inner', records('innerText', 'a\nb'), '+3-1');
var calls = [];
customElements.define('x-part', class extends HTMLElement {
	connectedCallback() { calls.push('in ' + this.id); }
	disconnectedCallback() { calls.push('out ' + this.id); }
});
root.innerHTML = 'one<b><x-part id="p"></x-part></b><x-part id="q"></x-part>';
calls.length = 0;
root.querySelector('b').outerText = 'x\ny';
equal('callbacks-outer', calls.join(), 'out p');
root.innerHTML = '<b><x-part id="r"></x-part></b>';
calls.length = 0;
root.querySelector('b').innerText = 'x';
equal('callbacks-inner', calls.join(), 'out r');
function ranged(pick, offset) {
	root.innerHTML = 'one<b>two</b>three';
	var node = pick(), range = document.createRange();
	range.setStart(node, offset);
	range.setEnd(node, offset);
	root.querySelector('b').outerText = 'new\nline';
	var where = range.startContainer === root ? 'root' : range.startContainer.nodeType === 3 ? range.startContainer.data : range.startContainer.nodeName;
	return where + ' ' + range.startOffset;
}
equal('range-before', ranged(function () { return root.firstChild; }, 2), 'onenew 2');
equal('range-replaced', ranged(function () { return root.childNodes[1].firstChild; }, 1), 'root 1');
equal('range-after', ranged(function () { return root.lastChild; }, 2), 'root 3');
console.log(failed ? 'DONE FAIL' : 'DONE PASS');
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out" 2>&1
grep -a -E '^(PASS|FAIL|Uncaught)' "$work/out"
if grep -q '^DONE PASS$' "$work/out" && ! grep -q -E '^(FAIL|Uncaught) ' "$work/out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL ($work)"
exit 1
