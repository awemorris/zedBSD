#!/bin/sh
# Checks Selection.collapse, setPosition, extend, and setBaseAndExtent handling
# of null, undefined, missing, and non-Node arguments (W3C Selection API
# section 3; WebIDL section 3.2.25).
# Last line: browser-selection-nullable-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-nullable-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-selection-nullable-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-selection-nullable.XXXXXX") || exit 1
fi

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>selection nullable</title>
<p id="p">hello world</p>
<script>
var failed = 0;
var sel = window.getSelection();
var tn = document.getElementById('p').firstChild;

function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + JSON.stringify(got) + ', want ' + JSON.stringify(want));
		failed = 1;
	}
}

function runCall(fn) {
	sel.removeAllRanges();
	var r = document.createRange();
	r.setStart(tn, 1);
	r.setEnd(tn, 5);
	sel.addRange(r);
	try {
		fn();
		return 'OK|' + sel.rangeCount + '|' + sel.anchorOffset + '|' + sel.focusOffset;
	} catch (e) {
		return 'ERR|' + e.name + '|' + sel.rangeCount;
	}
}

check('collapse()', runCall(function () { sel.collapse(); }), 'ERR|TypeError|1');
check('collapse(undefined, 0)', runCall(function () { sel.collapse(undefined, 0); }), 'OK|0|0|0');
check('collapse(null, 0)', runCall(function () { sel.collapse(null, 0); }), 'OK|0|0|0');
check('collapse(undefined)', runCall(function () { sel.collapse(undefined); }), 'OK|0|0|0');
check('collapse(null)', runCall(function () { sel.collapse(null); }), 'OK|0|0|0');
check('collapse({}, 0)', runCall(function () { sel.collapse({}, 0); }), 'ERR|TypeError|1');

check('setPosition()', runCall(function () { sel.setPosition(); }), 'ERR|TypeError|1');
check('setPosition(undefined, 0)', runCall(function () { sel.setPosition(undefined, 0); }), 'OK|0|0|0');
check('setPosition(null, 0)', runCall(function () { sel.setPosition(null, 0); }), 'OK|0|0|0');
check('setPosition(undefined)', runCall(function () { sel.setPosition(undefined); }), 'OK|0|0|0');
check('setPosition(null)', runCall(function () { sel.setPosition(null); }), 'OK|0|0|0');
check('setPosition({}, 0)', runCall(function () { sel.setPosition({}, 0); }), 'ERR|TypeError|1');

check('extend(undefined, 0)', runCall(function () { sel.extend(undefined, 0); }), 'ERR|TypeError|1');
check('extend(null, 0)', runCall(function () { sel.extend(null, 0); }), 'ERR|TypeError|1');
check('extend({}, 0)', runCall(function () { sel.extend({}, 0); }), 'ERR|TypeError|1');

check('setBaseAndExtent(undefined,0,tn,1)', runCall(function () { sel.setBaseAndExtent(undefined, 0, tn, 1); }), 'OK|0|0|0');
check('setBaseAndExtent(null,0,tn,1)', runCall(function () { sel.setBaseAndExtent(null, 0, tn, 1); }), 'OK|0|0|0');
check('setBaseAndExtent(tn,2,undefined,1)', runCall(function () { sel.setBaseAndExtent(tn, 2, undefined, 1); }), 'OK|1|2|2');
check('setBaseAndExtent(tn,2,null,1)', runCall(function () { sel.setBaseAndExtent(tn, 2, null, 1); }), 'OK|1|2|2');
check('setBaseAndExtent({},0,tn,1)', runCall(function () { sel.setBaseAndExtent({}, 0, tn, 1); }), 'ERR|TypeError|1');
check('setBaseAndExtent(tn,0,{},1)', runCall(function () { sel.setBaseAndExtent(tn, 0, {}, 1); }), 'ERR|TypeError|1');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=800 --height=400 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
