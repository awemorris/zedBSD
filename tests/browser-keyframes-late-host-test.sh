#!/bin/sh
# An @keyframes that comes or goes starts and ends the animations of what names
# it (an element, a pseudo-element, an element inside an svg or without a box),
# and one that nothing names leaves the layout standing.
# Last line: browser-keyframes-late-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-keyframes-late-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-keyframes-late.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-keyframes-late-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<style>div { width: 100px; height: 20px } #before::before { content: 'b' }</style>
<div id="host"></div><p id="tail">Tail</p><div id="many"></div>
<script>
const id = name => document.getElementById(name), seen = [];
addEventListener('animationstart', e => seen.push(e.animationName + e.pseudoElement));
const sheet = text => { const e = document.createElement('style'); e.textContent = text; document.head.append(e); return e; };
const frame = () => new Promise(done => requestAnimationFrame(() => setTimeout(done, 30)));
const check = (name, ok) => console.log((ok ? 'PASS ' : 'FAIL ') + name + ' ' + seen);
const kinds = {
	'an element': ['<div id="x" style="animation: k 100s"></div>', '', 'k'],
	'a ::before': ['<div id="before"></div>', '#before::before { animation: k 100s }', 'k::before'],
	'an element inside an svg': ['<svg><rect id="x" width="9" height="9" style="animation: k 100s"/></svg>', '', 'k'],
	'an element of display: contents': ['<div style="display: contents; animation: k 100s">c</div>', '', 'k'],
	'the second animation of a list': ['<div style="animation: none, k 100s"></div>', '', 'k']
};
(async () => {
	/* The keyframes come after the style that names them. */
	for (const name in kinds) {
		const [html, rule, event] = kinds[name], own = sheet(rule);
		id('host').innerHTML = html;
		await frame();
		seen.length = 0;
		const none = document.getAnimations().length;
		const frames = sheet('@keyframes k { from { opacity: 0 } to { opacity: 1 } }');
		const running = document.getAnimations().length;
		await frame();
		await frame();
		check(name + ' starts', none === 0 && running === 1 && seen.join() === event);
		frames.remove();
		check(name + ' ends', document.getAnimations().length === 0);
		await frame();
		own.remove();
	}
	id('host').innerHTML = '';
	id('tail').getBoundingClientRect();

	/* Keyframes no style names leave the layout standing (the count is looked at outside). */
	for (let i = 0; i < 60; i++) {
		sheet('@keyframes none' + i + ' { to { color: red } }');
		id('tail').getBoundingClientRect();
	}
	console.log('done');
})();
</script>
HTML

# The page writes a line for each check, and "done" after the last.
BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"

# The layouts made (one more for each of the 60 keyframes nothing names otherwise).
layouts=$(sed -n 's/^layout-cache:.* layouts=\([0-9]*\).*/\1/p' "$work/out.log" | tail -1)
echo "$name: $layouts layouts"
if [ "${layouts:-999}" -gt 40 ]; then
	echo "$name: FAIL"
	exit 1
fi
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
