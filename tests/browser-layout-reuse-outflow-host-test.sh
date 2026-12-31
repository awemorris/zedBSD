#!/bin/sh
# A block with boxes out of the flow that a box above it contains is kept when the
# page around it is laid out again, and those boxes are placed again in what
# contains them now.
# Last line: browser-layout-reuse-outflow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-reuse-outflow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-layout-reuse-outflow.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-layout-reuse-outflow-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html>
<style>
body { margin: 8px; font: 16px serif }
#outer { width: 500px; border: 3px solid; padding: 5px }
.abs { position: absolute; background: #cdf }
.item { margin: 4px }
#flex, #grid { display: flex; gap: 6px }
#grid { display: grid; grid-template-columns: 1fr 2fr }
</style>
<p id="lead">Lead</p>
<div id="outer">
<div class="item"><p>static <span class="abs">at its place</span> after</p></div>
<div class="item"><p>corner <span class="abs" style="top: 0; right: 0">top right</span></p></div>
<div class="item"><p>bottom <span class="abs" style="bottom: 2px; left: 10%">bottom left</span></p></div>
<div class="item"><p>share <span class="abs" style="left: 5%; width: 40%; height: 10%">part of it</span></p></div>
<div class="item"><div><div class="abs" style="left: 20px"><p>one</p><i class="abs" style="top: 100%">in one</i></div></div><p>nest</p></div>
<div class="item" dir="rtl"><p>right <span class="abs">to left</span></p></div>
<div class="item"><p style="position: relative">held <span class="abs" style="right: 0">inside</span></p></div>
<div class="item" style="overflow: hidden; height: 30px"><p>clip <span class="abs" style="left: 300px">not cut</span></p></div>
<div class="item"><img class="abs" width="20" height="10"><div style="float: left; width: 40px; height: 30px"><b class="abs">f</b></div><p>beside</p></div>
<div id="flex"><div><p>a <span class="abs" style="z-index: -1">flex</span></p></div><div style="flex: 1"><div><p>b <span class="abs">item</span></p></div></div></div>
<div id="grid"><div><div><p>c <span class="abs">grid</span></p></div></div><div><p>d</p></div></div>
<table><tr><td><div><p>e <span class="abs" style="bottom: 0; right: 0">cell</span></p></div></td><td>f</td></tr></table>
<span id="line">line <span class="abs" style="left: 0">under</span></span>
<div class="item"><p>far <span class="abs" style="top: 1500px">below all</span></p></div>
</div>
<p id="tail">Tail</p>
<script>
const id = name => document.getElementById(name), outer = id('outer');
const boxes = root => [...root.querySelectorAll('*')].map(e => {
	const r = e.getBoundingClientRect();
	return [r.x, r.y, r.width, r.height].map(v => v.toFixed(2)).join(' ');
}).concat(document.documentElement.scrollHeight);

/* Each step changes the page after a layout; what comes out is compared with the same content in new elements, which nothing is kept of. */
function check(name, change) {
	boxes(outer);
	change();
	const kept = boxes(outer), copy = outer.cloneNode(true);
	outer.replaceWith(copy);
	const made = boxes(copy);
	copy.replaceWith(outer);
	const at = kept.findIndex((line, index) => line !== made[index]);
	console.log(at < 0 ? 'PASS ' + name : 'FAIL ' + name + ' at ' + at + ': ' + kept[at] + ' for ' + made[at]);
}
const style = outer.style;
check('text before', () => id('lead').textContent = 'More');
check('a taller block before', () => id('lead').style.height = '60px');
check('the block holds them', () => style.position = 'relative');
check('it is taller', () => style.minHeight = '900px');
check('it is wider at the padding', () => style.paddingRight = '40px');
check('it moves', () => id('lead').style.height = '20px');
check('it is narrower', () => style.width = '380px');
check('a line box holds one', () => id('line').style.position = 'relative');
check('it holds them no more', () => style.position = '');
check('a transform holds them', () => style.transform = 'translate(10px, 20px)');
check('none does', () => style.transform = '');
check('the flex container is narrower', () => id('flex').style.width = '300px');
check('the grid has other columns', () => id('grid').style.gridTemplateColumns = '2fr 1fr');
check('the body holds them', () => document.body.style.position = 'relative');
check('the body is narrower', () => document.body.style.width = '700px');
scrollTo(0, 200);
check('the page is scrolled', () => id('lead').textContent = 'Lead');
check('text after', () => id('tail').textContent = 'Last');
console.log('done');
</script>
HTML

# The page writes a line for each check, and "done" after the last.
BROWSER_LAYOUT_CACHE=verify BROWSER_LAYOUT_CACHE_STATS=1 timeout 60 "$browser" --run --width=800 --height=600 "$work/test.html" >"$work/out.log" 2>&1
grep -E 'PASS |FAIL ' "$work/out.log"

# The layouts told apart from ones made whole, and how many blocks were kept (124 without those blocks).
differ=$(sed -n 's/^layout-cache:.* mismatches=\([0-9]*\).*/\1/p' "$work/out.log" | tail -1)
kept=$(sed -n 's/^layout-cache:.* grafts=\([0-9]*\).*/\1/p' "$work/out.log" | tail -1)
echo "$name: $kept kept, $differ differ"
if [ "${differ:-1}" -ne 0 ] || [ "${kept:-0}" -lt 200 ]; then
	echo "$name: FAIL"
	exit 1
fi
if grep -q 'done$' "$work/out.log" && ! grep -q 'FAIL ' "$work/out.log"; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
