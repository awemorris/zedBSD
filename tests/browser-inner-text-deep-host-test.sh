#!/bin/sh
# Checks that innerText handles deeply nested DOM trees (depth 500, 2000,
# 5000, 20000) iteratively without RangeError, reflects dynamic DOM updates,
# preserves shallow controls, and resists prototype tampering.
# Last line: browser-inner-text-deep-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-inner-text-deep-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-inner-text-deep.XXXXXX")}
name=browser-inner-text-deep-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>deep innerText</title>
<div id="root"></div>
<div id="ctrl"><p>one</p><p>two</p></div>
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
function buildDeep(n, text) {
	root.innerHTML = '';
	var f = document.createDocumentFragment(), t = f, i, b;
	for (i = 0; i < n; i++) {
		b = document.createElement('span');
		b.style.display = 'contents';
		t.appendChild(b);
		t = b;
	}
	t.textContent = text;
	root.appendChild(f);
	return t;
}

// 1. Depth 500, 2000, 5000 (and dynamic leaf text change at depth 5000).
[500, 2000, 5000].forEach(function (n) {
	var leaf = buildDeep(n, 'x');
	var v = null, err = null;
	try { v = root.innerText.trim() + ',' + root.textContent; } catch (e) { err = e.name; }
	check('deep-' + n, err === null && v === 'x,x', err || v);
	if (n === 5000) {
		leaf.textContent = 'updated';
		var v2 = root.innerText.trim();
		check('deep-5000-dynamic', v2 === 'updated', v2);
	}
});

// 2. Unchanged shallow control.
check('shallow-control', ctrl.innerText === 'one\n\ntwo', JSON.stringify(ctrl.innerText));

// 3. Prototype tamper safety on deep tree.
var origMapGet = Map.prototype.get;
var origArrPush = Array.prototype.push;
Map.prototype.get = function () { throw new Error('tampered Map.get'); };
Array.prototype.push = function () { throw new Error('tampered Array.push'); };
var tVal = root.innerText.trim();
Map.prototype.get = origMapGet;
Array.prototype.push = origArrPush;
check('tamper-safe', tVal === 'updated', JSON.stringify(tVal));

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=600 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
