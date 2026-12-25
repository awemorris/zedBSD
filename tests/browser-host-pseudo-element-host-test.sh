#!/bin/sh
# Checks :host::before and :host(...)::after pseudo-elements, featureless host
# exclusion for bare ::before / *::before, and CSS Scoping cascade order
# (outer wins for normal declarations, inner wins for !important).
# Last line: browser-host-pseudo-element-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-host-pseudo-element-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-host-pseudo-element}
name=browser-host-pseudo-element-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
failed=0

cat > "$work/host-pseudo-element.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>host pseudo element</title>
<style>
#h2::before { color: rgb(0, 0, 255); background-color: rgb(10, 20, 30) !important; }
div.outer-spec::before { color: rgb(0, 100, 200); }
</style>
<div id="h1" class="on"></div>
<div id="h2" class="outer-spec a b"></div>
<div id="h3"></div>
<script>
function check(label, got, want) {
	if (got === want) {
		console.log('PASS ' + label);
	} else {
		console.log('FAIL ' + label + ': got ' + String(got) + ', want ' + String(want));
	}
}

/* 1. Basic :host::before and :host(.on)::after + inner element regression. */
var h1 = document.getElementById('h1');
var sr1 = h1.attachShadow({ mode: 'open' });
sr1.innerHTML = '<style>' +
	':host { color: rgb(11, 22, 33); }' +
	':host::before { content: "A"; color: rgb(255, 0, 0); }' +
	':host(.on)::after { content: "B"; color: rgb(0, 128, 0); }' +
	'span::before { content: "S"; color: rgb(50, 60, 70); }' +
	'</style><span id="s"></span>';

check('host-self-color', getComputedStyle(h1).color, 'rgb(11, 22, 33)');
check('host-before-content', getComputedStyle(h1, '::before').content, '"A"');
check('host-before-color', getComputedStyle(h1, '::before').color, 'rgb(255, 0, 0)');
check('host-fn-after-content', getComputedStyle(h1, '::after').content, '"B"');
check('host-fn-after-color', getComputedStyle(h1, '::after').color, 'rgb(0, 128, 0)');
check('inner-span-before', getComputedStyle(sr1.getElementById('s'), '::before').color, 'rgb(50, 60, 70)');

h1.className = '';
check('host-fn-after-off', getComputedStyle(h1, '::after').content, 'none');

/* 2. CSS Scoping cascade order: outer wins for normal, shadow wins for !important. */
var h2 = document.getElementById('h2');
var sr2 = h2.attachShadow({ mode: 'open' });
sr2.innerHTML = '<style>' +
	':host(#h2.outer-spec.a.b)::before { content: "shadow"; color: rgb(255, 0, 0); background-color: rgb(200, 100, 50) !important; }' +
	'</style>';

check('cascade-normal-outer-wins', getComputedStyle(h2, '::before').color, 'rgb(0, 0, 255)');
check('cascade-important-inner-wins', getComputedStyle(h2, '::before').backgroundColor, 'rgb(200, 100, 50)');
check('cascade-shadow-content-applied', getComputedStyle(h2, '::before').content, '"shadow"');

/* 3. Bare ::before and *::before inside shadow root must NOT match the featureless host. */
var h3 = document.getElementById('h3');
var sr3 = h3.attachShadow({ mode: 'open' });
sr3.innerHTML = '<style>::before { content: "BAD1"; } *::before { content: "BAD2"; }</style>';
check('bare-before-no-host-match', getComputedStyle(h3, '::before').content, 'none');
</script>
HTML

timeout 60 "$browser" --run "$work/host-pseudo-element.html" > "$work/host-pseudo-element.out" 2>&1
grep -E '^(PASS|FAIL) ' "$work/host-pseudo-element.out" > "$work/host-pseudo-element.got" || true
cat "$work/host-pseudo-element.got"

if [ ! -s "$work/host-pseudo-element.got" ] || grep -q '^FAIL ' "$work/host-pseudo-element.got"; then
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
