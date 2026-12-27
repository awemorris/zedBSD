#!/bin/sh
# Checks mask and -webkit-mask shorthand validation: standard mask rejects
# text clip box in any layer, accepts no-clip, rejects duplicate mode/composite
# keywords and non-adjacent repeat keywords; stylesheet -webkit-mask accepts
# text in any layer and rejects no-clip.
# Last line: browser-css-mask-shorthand-validation-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-mask-shorthand-validation-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-css-mask-shorthand-validation}
name=browser-css-mask-shorthand-validation-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>CSS mask and -webkit-mask shorthand validation</title>
<style>
#wk-text { -webkit-mask: url(a) text; }
#wk-text2 { -webkit-mask: url(a), url(b) text; }
#wk-noclip { -webkit-mask: url(a) no-clip border-box; }
#std-text { mask: url(a), url(b) text; }
#std-rep { mask: url(a) repeat 0 0 repeat; }
#std-noclip { mask: url(a) no-clip border-box; }
</style>
<div id="d"></div>
<div id="wk-text"></div>
<div id="wk-text2"></div>
<div id="wk-noclip"></div>
<div id="std-text"></div>
<div id="std-rep"></div>
<div id="std-noclip"></div>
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
var cases = [
	["url(a), url(b) text", false],
	["url(a) text", false],
	["url(a) alpha luminance", false],
	["url(a) add subtract", false],
	["url(a) repeat 0 0 repeat", false],
	["url(a) text, url(b)", false],
	["url(a) no-clip border-box", true],
	["url(a), url(b)", true],
	["url(a) repeat no-repeat", true]
];
cases.forEach(function(c, i) {
	d.style.cssText = '';
	d.style.setProperty('mask', c[0]);
	check('mask:' + i + ':' + c[0], d.style.length > 0, c[1]);
});

check('sheet:wk-text', getComputedStyle(document.getElementById('wk-text')).maskImage !== 'none', true);
check('sheet:wk-text2', getComputedStyle(document.getElementById('wk-text2')).maskImage !== 'none', true);
check('sheet:wk-noclip', getComputedStyle(document.getElementById('wk-noclip')).maskImage, 'none');
check('sheet:std-text', getComputedStyle(document.getElementById('std-text')).maskImage, 'none');
check('sheet:std-rep', getComputedStyle(document.getElementById('std-rep')).maskImage, 'none');
check('sheet:std-noclip', getComputedStyle(document.getElementById('std-noclip')).maskImage !== 'none', true);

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
