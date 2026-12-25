#!/bin/sh
# Checks that negative pure-percentage calc() values on min-*/max-* clamp to 0%
# at computed-value time while mixed calc() stays unsimplified, and that
# unitless line-height: 1e400 / calc(infinity) clamps to a finite maximum
# instead of serializing as infpx (CSS Values 4 section 10.7 & 10.9).
# Last line: browser-calc-clamp-lineheight-inf-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-calc-clamp-lineheight-inf-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-calc-clamp-lineheight-inf}
name=browser-calc-clamp-lineheight-inf-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>negative percent calc clamping and infinite line-height</title>
<style>
#z1 { min-width: calc(-10%); }
#z2 { max-width: calc(-10%); }
#z3 { min-height: calc(-10% - 5px); }
#z4 { width: calc(-10%); }
#z5 { padding-left: calc(-10%); }
#z6 { min-width: calc(10% - 50px); }
#z7 { line-height: 1e400; }
#z8 { line-height: calc(infinity); }
#z9 { line-height: 1e400px; }
#z10 { min-width: calc(-10% + 0px); }
#z11 { max-height: calc(-25%); }
</style>
<body>
<div id=z1></div><div id=z2></div><div id=z3></div><div id=z4></div><div id=z5></div>
<div id=z6></div><div id=z7></div><div id=z8></div><div id=z9></div><div id=z10></div><div id=z11></div>
<script>
var failed = 0;
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + got + ' want ' + want);
		failed = 1;
	}
}
var c = getComputedStyle;
check('min-width-neg-pct', c(z1).minWidth, '0%');
check('max-width-neg-pct', c(z2).maxWidth, '0%');
check('min-height-mixed-kept', c(z3).minHeight, 'calc(-10% - 5px)');
check('width-neg-pct', c(z4).width, '0px');
check('padding-neg-pct', c(z5).paddingLeft, '0px');
check('min-width-mixed-kept', c(z6).minWidth, 'calc(10% - 50px)');
check('min-width-neg-pct-plus-0px', c(z10).minWidth, '0%');
check('max-height-neg-pct', c(z11).maxHeight, '0%');

var lh7 = c(z7).lineHeight;
var lh8 = c(z8).lineHeight;
var lh9 = c(z9).lineHeight;
check('line-height-1e400-finite', String(lh7 !== 'infpx' && lh7.indexOf('inf') === -1 && isFinite(parseFloat(lh7)) && parseFloat(lh7) > 1e30), 'true');
check('line-height-calc-inf-finite', String(lh8 !== 'infpx' && lh8.indexOf('inf') === -1 && isFinite(parseFloat(lh8)) && parseFloat(lh8) > 1e30), 'true');
check('line-height-1e400px-unchanged', lh9, '3.35544e+07px');
console.log('DONE ' + (failed === 0 ? 'PASS' : 'FAIL'));
</script>
</body>
HTML

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=300 "$work/test.html" > "$work/test.out" 2>&1
grep -E '^(PASS|FAIL|DONE) ' "$work/test.out"
if grep -q '^DONE PASS$' "$work/test.out"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
