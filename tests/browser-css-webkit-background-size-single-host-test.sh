#!/bin/sh
# Checks that legacy -webkit-background-size with a single length or percentage
# duplicates that value to both width and height (unlike standard
# background-size, whose omitted height is auto), while keeping two-value
# and keyword forms intact.
# Last line: browser-css-webkit-background-size-single-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-webkit-background-size-single-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-webkit-background-size-single}
name=browser-css-webkit-background-size-single-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>-webkit-background-size single value</title>
<style>
#wk-px { -webkit-background-size: 10px; }
#wk-pct { -webkit-background-size: 50%; }
#wk-calc { -webkit-background-size: calc(10px + 5px); }
#wk-two { -webkit-background-size: 10px 20px; }
#wk-auto { -webkit-background-size: auto; }
#wk-cover { -webkit-background-size: cover; }
#wk-contain { -webkit-background-size: contain; }
#std-px { background-size: 10px; }
#std-pct { background-size: 50%; }
</style>
<div id="wk-px"></div>
<div id="wk-pct"></div>
<div id="wk-calc"></div>
<div id="wk-two"></div>
<div id="wk-auto"></div>
<div id="wk-cover"></div>
<div id="wk-contain"></div>
<div id="std-px"></div>
<div id="std-pct"></div>
<script>
var failed = 0;
function check(label, got, expected) {
	if (got === expected) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': expected ' + expected + ', got ' + got);
		failed = 1;
	}
}
function bs(id) {
	return getComputedStyle(document.getElementById(id)).backgroundSize;
}

check('wk:10px', bs('wk-px'), '10px 10px');
check('wk:50%', bs('wk-pct'), '50% 50%');
check('wk:calc', bs('wk-calc'), '15px 15px');
check('wk:two', bs('wk-two'), '10px 20px');
check('wk:auto', bs('wk-auto'), 'auto');
check('wk:cover', bs('wk-cover'), 'cover');
check('wk:contain', bs('wk-contain'), 'contain');
check('std:10px', bs('std-px'), '10px auto');
check('std:50%', bs('std-pct'), '50% auto');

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
