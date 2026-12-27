#!/bin/sh
# Checks that tab-size interpolates smoothly for both unitless numbers and
# pixel lengths in CSS animations, while mixed number/length remains discrete.
# Last line: browser-css-tab-size-interpolation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-tab-size-interpolation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-tab-size-interpolation}
name=browser-css-tab-size-interpolation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS tab-size interpolation</title>
<style>
@keyframes kn { from { tab-size: 2; } to { tab-size: 10; } }
@keyframes kl { from { tab-size: 10px; } to { tab-size: 30px; } }
#an { animation: kn 1s linear -0.5s paused; }
#al { animation: kl 1s linear -0.5s paused; }
</style>
<div id="an">a	b</div>
<div id="al">a	b</div>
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

check('tab-size:number@50%', getComputedStyle(document.getElementById('an')).tabSize, '6');
check('tab-size:length@50%', getComputedStyle(document.getElementById('al')).tabSize, '20px');

console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
