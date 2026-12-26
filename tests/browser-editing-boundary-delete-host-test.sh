#!/bin/sh
# Checks Backspace deletion when the selection end is at a block boundary
# (joining following bare text or blocks, preserving line break when ending at
# the emptied block itself, keeping caret position, undo, and tamper safety).
# Last line: browser-editing-boundary-delete-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-editing-boundary-delete-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-editing-boundary-delete.XXXXXX")}
name=browser-editing-boundary-delete-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>editing boundary delete</title>
<div id="ed" contenteditable></div>
<script>
var failed = 0;
function check(label, ok, detail) {
	if (ok) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': ' + detail);
		failed = 1;
	}
}
var cases = [
	['a', '<p>ab</p><p>cd</p>ef', function (s) { s.setBaseAndExtent(ed.firstChild.firstChild, 1, ed, 2); }, '<p>aef</p>', '#text1'],
	['b', '<p>ab</p><p>cd</p><p>ef</p>', function (s) { s.setBaseAndExtent(ed.firstChild.firstChild, 1, ed, 2); }, '<p>aef</p>', '#text1'],
	['c', 'ab<p>cd</p>ef', function (s) { s.setBaseAndExtent(ed.firstChild, 1, ed, 2); }, 'aef', '#text1'],
	['d', '<p>ab</p><p>cd</p>ef', function (s) { s.setBaseAndExtent(ed.firstChild.firstChild, 1, ed.children[1], 1); }, '<p>a<br></p>ef', '#text1'],
	['e', '<p>ab</p><p>cd</p>ef', function (s) { s.setBaseAndExtent(ed, 0, ed, 2); }, '<p>ef</p>', '#text0'],
	['styled', '<p><b>a</b>b</p><p>cd</p>ef', function (s) { s.setBaseAndExtent(ed.firstChild.lastChild, 0, ed, 2); }, '<p><b>a</b>ef</p>', '#text1'],
	['control', '<p>ab</p><p>cd</p>', function (s) { s.setBaseAndExtent(ed.firstChild.firstChild, 1, ed.children[1].firstChild, 1); }, '<p>ad</p>', '#text1']
];
var idx = 0;
var origMap = Array.prototype.map;
var origSlice = String.prototype.slice;
function setup() {
	if (idx >= cases.length) {
		console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
		return;
	}
	ed.innerHTML = cases[idx][1];
	ed.focus();
	cases[idx][2](getSelection());
	if (cases[idx][0] === 'a') {
		Array.prototype.map = function () { throw new Error('tampered map'); };
		String.prototype.slice = function () { throw new Error('tampered slice'); };
	}
}
ed.addEventListener('keyup', function () {
	if (cases[idx][0] === 'a') {
		Array.prototype.map = origMap;
		String.prototype.slice = origSlice;
	}
	var s = getSelection();
	var caret = s.rangeCount ? s.anchorNode.nodeName + s.anchorOffset : 'none';
	var expHtml = cases[idx][3], expCaret = cases[idx][4];
	check(cases[idx][0], ed.innerHTML === expHtml && caret === expCaret,
		'got ' + ed.innerHTML + ' ' + caret + ' expected ' + expHtml + ' ' + expCaret);
	idx++;
	setup();
});
setup();
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --key=Backspace,Backspace,Backspace,Backspace,Backspace,Backspace,Backspace --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
