#!/bin/sh
# Checks that changing min, max, or step on a range input without a value
# attribute preserves and re-sanitizes the current value instead of jumping
# to a new midpoint, while keeping the dirty value flag clear.
# Last line: browser-range-constraint-value-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-range-constraint-value-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-range-constraint-value.XXXXXX")}
name=browser-range-constraint-value-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>range constraint value</title>
<body>
<input id="r1" type="range" max="100">
<input id="r2" type="range" min="0" max="100">
<input id="r3" type="range">
<input id="r-order1" type="range" max="60">
<input id="r-order2" max="60" type="range">
<form id="f"><input id="r-reset" type="range"></form>
<script>
var failed = 0;
function check(label, got, want) {
  if (got === want) {
    console.log('PASS ' + label);
  } else {
    console.log('FAIL ' + label + ': got=' + got + ' want=' + want);
    failed = 1;
  }
}

check('parse-order1', document.getElementById('r-order1').value, '30');
check('parse-order2', document.getElementById('r-order2').value, '30');

var r1 = document.getElementById('r1');
check('r1-init', r1.value, '50');
r1.max = '60';
check('r1-max60', r1.value, '50');
r1.max = '40';
check('r1-max40', r1.value, '40');
r1.max = '100';
check('r1-max100', r1.value, '40');

var r2 = document.getElementById('r2');
check('r2-init', r2.value, '50');
r2.min = '80';
check('r2-min80', r2.value, '80');

var r3 = document.getElementById('r3');
r3.max = '60';
check('r3-unread-max60', r3.value, '50');
r3.setAttribute('value', '20');
check('r3-clean-setattr', r3.value, '20');
r3.max = '10';
check('r3-max10', r3.value, '10');
r3.setAttribute('value', '5');
check('r3-clean-setattr2', r3.value, '5');

var rr = document.getElementById('r-reset');
rr.max = '60';
check('rr-max60', rr.value, '50');
document.getElementById('f').reset();
check('rr-after-reset', rr.value, '30');

console.log(failed ? 'RANGE_VAL_FAIL' : 'RANGE_VAL_PASS');
</script>
</body>
HTML

out=$(timeout 30 "$browser" --run --settle-ms=200 "$work/test.html" 2>&1) || {
	echo "$out"
	echo "$name: FAIL (run)"
	exit 1
}
echo "$out" | grep -q '^RANGE_VAL_PASS$' || {
	echo "$out"
	echo "$name: FAIL"
	exit 1
}

echo "$name: PASS"
