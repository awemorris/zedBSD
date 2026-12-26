#!/bin/sh
# Checks dir="auto" on auto-directionality form-associated elements (input types
# and textarea), including empty/neutral values, non-auto-directionality input
# types, and style invalidation when .value or the value attribute changes.
# Last line: browser-dir-auto-control-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-dir-auto-control-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-dir-auto-control}
name=browser-dir-auto-control-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/dir-auto-control.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>dir auto control</title>
<style>
:dir(rtl) { color: rgb(200, 0, 0); }
:dir(ltr) { color: rgb(0, 0, 200); }
</style>
<input id="inp" dir="auto" value="hello">
<input id="clean" dir="auto" value="hello">
<textarea id="ta" dir="auto">שלום</textarea>
<div id="rtlwrap" dir="rtl"><input id="telplain" type="tel" value="שלום"><input id="telauto" type="tel" dir="auto" value="שלום"></div>
<div id="d1" dir="auto">שלום</div>
<div id="d2" dir="auto">hello</div>
<div id="d3" dir="auto">12345</div>
<div id="d4" dir="auto"><textarea>שלום</textarea>hello</div>
<script>
var RTL_COLOR = 'rgb(200, 0, 0)';
var LTR_COLOR = 'rgb(0, 0, 200)';
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + String(got) + ', want ' + String(want));
	}
}

/* 1. All auto-directionality input types read their current value. */
var autoTypes = ['hidden', 'text', 'search', 'tel', 'url', 'email', 'password', 'submit', 'reset', 'button', 'unknown-type'];
for (var i = 0; i < autoTypes.length; i++) {
	var t = autoTypes[i];
	var el = document.createElement('input');
	el.setAttribute('type', t);
	el.setAttribute('dir', 'auto');
	el.setAttribute('value', 'שלום');
	document.body.appendChild(el);
	check('auto-type-' + t + '-rtl', el.matches(':dir(rtl)'), true);
	el.value = '12345';
	check('auto-type-' + t + '-neutral', el.matches(':dir(ltr)'), true);
	el.value = '';
	check('auto-type-' + t + '-empty', el.matches(':dir(ltr)'), true);
}

/* 2. Non-auto-directionality input types do not use their value for dir="auto". */
var nonAutoTypes = ['checkbox', 'radio', 'number', 'range', 'color', 'date'];
for (var j = 0; j < nonAutoTypes.length; j++) {
	var nt = nonAutoTypes[j];
	var nel = document.createElement('input');
	nel.setAttribute('type', nt);
	nel.setAttribute('dir', 'auto');
	nel.setAttribute('value', 'שלום');
	document.body.appendChild(nel);
	check('non-auto-type-' + nt + '-ltr', nel.matches(':dir(ltr)'), true);
}

/* 3. Dynamic .value updates invalidate :dir() and computed direction on input. */
var inp = document.getElementById('inp');
check('inp-init-dir', getComputedStyle(inp).direction, 'ltr');
check('inp-init-color', getComputedStyle(inp).color, LTR_COLOR);
inp.value = 'שלום';
check('inp-rtl-match', inp.matches(':dir(rtl)'), true);
check('inp-rtl-dir', getComputedStyle(inp).direction, 'rtl');
check('inp-rtl-color', getComputedStyle(inp).color, RTL_COLOR);
inp.value = '';
check('inp-empty-match', inp.matches(':dir(ltr)'), true);
check('inp-empty-dir', getComputedStyle(inp).direction, 'ltr');
check('inp-empty-color', getComputedStyle(inp).color, LTR_COLOR);
inp.value = '123 !@#';
check('inp-neutral-dir', getComputedStyle(inp).direction, 'ltr');
check('inp-neutral-color', getComputedStyle(inp).color, LTR_COLOR);

/* 4. Clean input value attribute change invalidates :dir() style. */
var clean = document.getElementById('clean');
check('clean-init-color', getComputedStyle(clean).color, LTR_COLOR);
clean.setAttribute('value', 'שלום');
check('clean-attr-rtl-color', getComputedStyle(clean).color, RTL_COLOR);
check('clean-attr-rtl-dir', getComputedStyle(clean).direction, 'rtl');

/* 5. Textarea dir="auto" reads current .value (not child text when dirty). */
var ta = document.getElementById('ta');
check('ta-init-rtl', ta.matches(':dir(rtl)'), true);
check('ta-init-color', getComputedStyle(ta).color, RTL_COLOR);
ta.value = 'hello';
check('ta-ltr-match', ta.matches(':dir(ltr)'), true);
check('ta-ltr-color', getComputedStyle(ta).color, LTR_COLOR);
ta.value = 'שלום';
check('ta-rtl2-color', getComputedStyle(ta).color, RTL_COLOR);
ta.value = '';
check('ta-empty-dirty-match', ta.matches(':dir(ltr)'), true);
check('ta-empty-dirty-color', getComputedStyle(ta).color, LTR_COLOR);
ta.value = '9876';
check('ta-neutral-color', getComputedStyle(ta).color, LTR_COLOR);

/* 6. Regression cases that must remain unchanged. */
check('tel-plain-ltr', document.getElementById('telplain').matches(':dir(ltr)'), true);
check('tel-auto-rtl', document.getElementById('telauto').matches(':dir(rtl)'), true);
check('div-rtl', document.getElementById('d1').matches(':dir(rtl)'), true);
check('div-ltr', document.getElementById('d2').matches(':dir(ltr)'), true);
check('div-neutral', document.getElementById('d3').matches(':dir(ltr)'), true);
check('div-skip-textarea', document.getElementById('d4').matches(':dir(ltr)'), true);
</script>
HTML

timeout 60 "$browser" --run "$work/dir-auto-control.html" > "$work/dir-auto-control.out" 2>&1
grep -E '^(PASS|FAIL) ' "$work/dir-auto-control.out" > "$work/dir-auto-control.got" || true
cat "$work/dir-auto-control.got"

if [ ! -s "$work/dir-auto-control.got" ] || grep -q '^FAIL ' "$work/dir-auto-control.got"; then
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
