#!/bin/sh
# What a scroller shows is held in place when content above it changes its size,
# but not when an element inside goes out of the flow or comes back into it.
# Last line: browser-scroll-anchor-flow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-scroll-anchor-flow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-scroll-anchor-flow.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-scroll-anchor-flow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<style>body { margin: 0 } .r { height: 100px } #n { height: 56px } #s { height: 300px; overflow: auto }</style>
<div class="r"></div><div id="n">nav <i id="in">x</i></div><div id="p">p</div>
<script>for (let i = 0; i < 60; i++) document.write('<div class="r">' + i + '</div>');</script>
<div id="s"><div id="sn" style="height: 40px">n</div><script>for (let i = 0; i < 20; i++) document.write('<div class="r">s' + i + '</div>');</script></div>
<script>
const frame = () => new Promise(done => requestAnimationFrame(() => requestAnimationFrame(() => setTimeout(done, 20))));
const [n, i, p, s, sn] = ['n', 'in', 'p', 's', 'sn'].map(name => document.getElementById(name)), page = document.scrollingElement;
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
	await test('a height above is held', page, 754, [[n, 'height', '10px']]);
	await test('out of the flow by fixed is not', page, 800, [[n, 'position', 'fixed']]);
	await test('nor by absolute', page, 800, [[n, 'position', 'absolute']]);
	await test('a float is held', page, 744, [[n, 'float', 'left']]);
	await test('display: none is held', page, 744, [[n, 'display', 'none']]);
	await test('display: none and fixed is held', page, 744, [[n, 'display', 'none'], [n, 'position', 'fixed']]);
	await test('fixed, and a height elsewhere', page, 800, [[n, 'position', 'fixed'], [p, 'height', '200px']]);
	await test('fixed below, and a height above', page, 800, [[s, 'position', 'fixed'], [p, 'height', '200px']]);
	await test('an inline element fixed, and a height', page, 984, [[i, 'position', 'fixed'], [p, 'height', '200px']]);
	await test('in a scroller, out of the flow', s, 800, [[sn, 'position', 'absolute']]);
	await test('in a scroller, and out of the flow outside', s, 770, [[n, 'position', 'fixed'], [sn, 'height', '10px']]);
	s.scrollTop = 0;
	await test('out of the flow in a scroller, and a height outside', page, 754, [[sn, 'position', 'fixed'], [n, 'height', '10px']]);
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
