#!/bin/sh
# An answer of a :has() that changes restyles the element it is asked of alone
# when the rule styles that element, with what is inherited from it, and all
# below it when the rule styles those.
#   right: what each kind of rule gives after each change;
#   alone, below: a frame with two thousand elements whose answer changes a
#     hundred times, and the count of the styles computed.
# Last line: browser-css-has-subject-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-has-subject-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-css-has-subject.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-css-has-subject-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/right.html" <<'HTML'
<!DOCTYPE html>
<style>
#f:has([data-on]) { color: rgb(1, 0, 0); font-size: 20px; --v: on }
#f:has([data-on])::before { content: "b"; top: 1px; position: relative }
:is(#f:has([data-on])) { left: 1px }
#f:not(:has([data-on])) { left: 2px }
:is(#f:has([data-on])) .c { left: 3px }
#f { & :is(.d):has([data-on]) { left: 4px } &:has([data-on]) { .e { left: 5px } } }
:is(#f:has([data-on]) .g) { left: 6px }
#f:has([data-on]) ~ p { left: 7px }
:is(#f:has([data-on])) + p { right: 7px }
.w { width: 2em; color: inherit; height: var(--v, 1px) }
.v { --w: var(--v, off) }
#h:has([data-on])::part(p) { left: 8px }
body:has(#f [data-on]):not(.z) { min-height: 9px }
@media all { #f:has([data-on]):has(.c) { bottom: 1px } }
</style>
<div id="f"><div class="d"><i id="i" class="c"></i></div><b class="e w"><u class="g v"></u></b></div><p></p>
<div id="h"><i id="j"></i></div>
<script>
const at = selector => document.querySelector(selector), f = at('#f'), h = at('#h');
h.attachShadow({ mode: 'open' }).innerHTML = '<s part="p"></s><slot></slot>';
const part = h.shadowRoot.querySelector('s');
const read = () => {
	const of = (element, name, pseudo) => getComputedStyle(element, pseudo).getPropertyValue(name).trim();
	return [of(f, 'color'), of(f, 'font-size'), of(f, '--v'), of(f, 'left'), of(f, 'bottom'), of(f, 'top', '::before'), of(at('.d'), 'left'), of(at('.c'), 'left'), of(at('.e'), 'left'),
	    of(at('.e'), 'width'), of(at('.e'), 'color'), of(at('.g'), 'left'), of(at('.g'), '--w'), of(at('p'), 'left'), of(at('p'), 'right'), of(document.body, 'min-height'), of(part, 'left')].join(' ');
};
const off = 'rgb(0, 0, 0) 16px  2px auto auto auto auto auto 32px rgb(0, 0, 0) auto off auto auto 0px auto';
const on = 'rgb(1, 0, 0) 20px on 1px 1px 1px 4px 3px 5px 40px rgb(1, 0, 0) 6px on 7px 7px 9px 8px';
document.head.append(Object.assign(document.createElement('style'), { textContent: '.e { display: block }' }));
for (let round = 0; round < 4; round++) {
	for (const state of [false, true]) {
		at('#i').toggleAttribute('data-on', state);
		at('#j').toggleAttribute('data-on', state);
		const have = read(), want = state ? on : off;
		console.log((have === want ? 'PASS ' : 'FAIL ') + 'round ' + round + ' ' + state + (have === want ? '' : ': ' + have + ' wanted ' + want));
	}
}
console.log('done');
</script>
HTML

# The frame: with "alone" its rules style it, with "below" an element in it.
frame_page() {
	cat > "$work/$1.html" <<HTML
<!DOCTYPE html>
<style>
#f:has([data-on])$2 { top: 1px } :is(#f:has([data-on]))$2 { left: 1px }
</style>
<div id="f"><i id="i"></i></div>
<script>
const f = document.getElementById('f'), i = document.getElementById('i');
for (let n = 0; n < 1000; n++)
	f.append(Object.assign(document.createElement('p'), { innerHTML: '<b>x</b>' }));
document.body.getBoundingClientRect();
for (let n = 0; n < 100; n++) {
	i.toggleAttribute('data-on');
	document.body.getBoundingClientRect();
}
console.log('PASS the answer changed');
console.log('done');
</script>
HTML
}
frame_page alone ''
frame_page below ' b'

# Runs a page; the count of the styles computed goes to PAGE.count.
run() {
	BROWSER_LAYOUT_CACHE_STATS=1 timeout 120 "$browser" --run --width=800 --height=600 "$work/$1.html" >"$work/$1.log" 2>&1
	sed -n 's/^layout-cache:.* styles=\([0-9]*\).*/\1/p' "$work/$1.log" | tail -1 >"$work/$1.count"
	grep -E 'PASS |FAIL ' "$work/$1.log"
	grep -q 'done$' "$work/$1.log" || { echo "$name: $1 did not end"; failed=1; }
	if grep -q 'FAIL ' "$work/$1.log"; then
		failed=1
	fi
}
failed=0
run right
run alone
run below
echo "$name: styles computed $(cat "$work/alone.count") alone, $(cat "$work/below.count") below"
[ "$(cat "$work/alone.count")" -le 5000 ] || failed=1
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
