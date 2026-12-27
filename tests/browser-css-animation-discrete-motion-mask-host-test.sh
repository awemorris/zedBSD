#!/bin/sh
# Checks that @keyframes animations on discrete layout properties (display,
# float, clear, position, overflow) mark their motion channels as animated so
# allow-discrete transitions do not interfere or fire spurious transitionrun
# events.
# Last line: browser-css-animation-discrete-motion-mask-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-animation-discrete-motion-mask-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-animation-discrete-motion-mask}
name=browser-css-animation-discrete-motion-mask-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>Discrete animation channel masking</title>
<style>
@keyframes kd { from { display: block; } to { display: flex; } }
@keyframes kf { from { float: left; } to { float: right; } }
@keyframes kc { from { clear: left; } to { clear: right; } }
@keyframes kp { from { position: relative; } to { position: absolute; } }
@keyframes ko { from { overflow: hidden; } to { overflow: scroll; } }
#ed { display: block; animation: kd 0.2s linear forwards; transition: display 0.5s allow-discrete linear; }
#ef { float: left; animation: kf 0.2s linear forwards; transition: float 0.5s allow-discrete linear; }
#ec { clear: left; animation: kc 0.2s linear forwards; transition: clear 0.5s allow-discrete linear; }
#ep { position: relative; animation: kp 0.2s linear forwards; transition: position 0.5s allow-discrete linear; }
#eo { overflow: hidden; animation: ko 0.2s linear forwards; transition: overflow 0.5s allow-discrete linear; }
</style>
<div id="ed">d</div><div id="ef">f</div><div id="ec">c</div><div id="ep">p</div><div id="eo">o</div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + JSON.stringify(expected) + ', got ' + JSON.stringify(got));
		failed = 1;
	}
}
var items = [
	['display', ed, 'flex'],
	['float', ef, 'right'],
	['clear', ec, 'right'],
	['position', ep, 'absolute'],
	['overflow', eo, 'scroll']
];
var runs = {};
items.forEach(function(it) {
	runs[it[0]] = 0;
	it[1].addEventListener('transitionrun', function() { runs[it[0]]++; });
	getComputedStyle(it[1])[it[0]];
});
setTimeout(function() {
	items.forEach(function(it) {
		check(it[0] + ':runs', runs[it[0]], 0);
		check(it[0] + ':final', getComputedStyle(it[1])[it[0]], it[2]);
	});
	console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
}, 350);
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
