#!/bin/sh
# Checks range input value sanitization and keyboard stepping when no step
# multiple lies between the minimum and maximum (HTML Standard, Range state
# value sanitization algorithm).
# Last line: browser-range-step-bounds-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-range-step-bounds-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-range-step-bounds.XXXXXX")}
name=browser-range-step-bounds-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/static.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>range step bounds</title>
<body>
<input id="r1" type="range" max="100" step="300" value="200">
<input id="r2" type="range" max="100" step="300" value="-50">
<input id="r3" type="range" min="10" max="100" step="300" value="200">
<input id="r4" type="range" max="100" step="150" value="120">
<input id="r5" type="range" min="0" max="100" step="300" value="200">
<input id="r6" type="range" max="100" step="300">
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

check('r1-init', document.getElementById('r1').value, '100');
check('r2-init', document.getElementById('r2').value, '0');
check('r3-init', document.getElementById('r3').value, '10');
check('r4-init', document.getElementById('r4').value, '100');
check('r5-init', document.getElementById('r5').value, '0');
check('r6-init', document.getElementById('r6').value, '0');

var r1 = document.getElementById('r1');
r1.value = '50';
check('r1-set-50', r1.value, '50');
r1.value = '0';
check('r1-set-0', r1.value, '0');
r1.value = '100';
check('r1-set-100', r1.value, '100');
r1.value = '250';
check('r1-set-250', r1.value, '100');
r1.value = '-10';
check('r1-set-neg10', r1.value, '0');

console.log(failed ? 'STATIC_FAIL' : 'STATIC_PASS');
</script>
</body>
HTML

cat > "$work/key.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>range step bounds key</title>
<body>
<input id="r" type="range" max="100" step="300" value="200">
<script>
var r = document.getElementById('r');
var log = [];
r.addEventListener('input', function () { log.push('input:' + r.value); });
r.addEventListener('change', function () { log.push('change:' + r.value); });
r.addEventListener('keyup', function (e) {
  log.push('key:' + e.key + '=' + r.value);
  if (e.key === 'ArrowLeft') {
    var got = log.join(',');
    var want = 'key:ArrowRight=100,input:0,change:0,key:ArrowLeft=0';
    if (got === want) {
      console.log('KEY_PASS');
    } else {
      console.log('KEY_FAIL got=' + got + ' want=' + want);
    }
  }
});
r.focus();
</script>
</body>
HTML

out1=$(timeout 30 "$browser" --run --settle-ms=200 "$work/static.html" 2>&1) || {
	echo "$out1"
	echo "$name: FAIL (static run)"
	exit 1
}
echo "$out1" | grep -q '^STATIC_PASS$' || {
	echo "$out1"
	echo "$name: FAIL (static)"
	exit 1
}

out2=$(timeout 30 "$browser" --run --settle-ms=200 --key=ArrowRight,ArrowLeft "$work/key.html" 2>&1) || {
	echo "$out2"
	echo "$name: FAIL (key run)"
	exit 1
}
echo "$out2" | grep -q '^KEY_PASS$' || {
	echo "$out2"
	echo "$name: FAIL (key)"
	exit 1
}

echo "$name: PASS"
