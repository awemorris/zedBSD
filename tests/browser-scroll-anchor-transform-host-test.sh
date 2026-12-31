#!/bin/sh
# A transform of an element around what the person sees moves it: the scroll does
# not follow, while a transform that stays leaves the place held.
# Last line: browser-scroll-anchor-transform-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-anchor-transform-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-scroll-anchor-transform.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-scroll-anchor-transform-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<style>body { margin: 0 } .r { height: 100px } #n { height: 56px } #s { height: 300px; overflow: auto }</style>
<div class="r"></div><div id="n">nav <i id="in">x</i></div><div id="p">p</div>
<div id="w"><script>for (let i = 0; i < 60; i++) document.write('<div class="r">' + i + '</div>');</script>
</div><div id="s"><div id="sn" style="height: 40px">n</div><script>for (let i = 0; i < 20; i++) document.write('<div class="r">s' + i + '</div>');</script></div>
<script>
const frame = () => new Promise(done => requestAnimationFrame(() => requestAnimationFrame(() => setTimeout(done, 20))));
const [n, i, p, w] = ['n', 'in', 'p', 'w'].map(name => document.getElementById(name)), page = document.scrollingElement;
/* Each change is made and undone with the scroller at 800; the place it is at after the change and after the undoing. */
async function test(name, scroller, want, change) {
	scroller.scrollTop = 800;
	await frame();
	const kept = change.map(([element, property]) => element.style[property]);
	change.forEach(([element, property, value]) => element.style[property] = value);
	await frame();
	const got = scroller.scrollTop;
	change.forEach(([element, property], index) => element.style[property] = kept[index]);
	await frame();
	console.log((got === want && scroller.scrollTop === 800 ? 'PASS ' : 'FAIL ') + name + ' ' + got + ' ' + scroller.scrollTop);
}
onload = async () => {
	await test('nothing of a transform: held', page, 754, [[n, 'height', '10px']]);
	for (const set of [false, true]) {
		if (set) { w.style.transform = 'translateY(-20px)'; w.style.translate = '0 -20px'; }
		for (const [property, value] of [['transform', 'translateY(-50px)'], ['translate', '0 -50px'], ['scale', '1 0.9'], ['rotate', '1deg'], ['transformOrigin', '0 0']]) {
			if (property === 'transformOrigin' && !set) continue;
			await test(property + (set ? ' changed' : ' set') + ' around it, and a height above', page, 800, [[w, property, value], [n, 'height', '10px']]);
		}
		await test('a transform around it alone', page, 800, [[w, 'transform', 'translateY(-50px)']]);
	}
	/* One that goes on moving by a transition. */
	w.style.cssText = 'transition: transform 200ms linear';
	await frame();
	w.style.transform = 'translateY(-60px)';
	const seen = new Set();
	for (let step = 0; step < 6; step++) { await frame(); seen.add(page.scrollTop); }
	await new Promise(done => setTimeout(done, 200));
	seen.add(page.scrollTop);
	console.log(([...seen].join() === '800' ? 'PASS ' : 'FAIL ') + 'a transition of transform ' + [...seen]);
	console.log('done');
};
</script>
HTML

# The page writes a line for each check, and "done" after the last.
timeout 60 "$browser" --run --width=800 --height=600 --threads --settle-ms=5000 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
