#!/bin/sh
# Checks transferred max-height and min-height constraints through aspect-ratio
# on grid items for both pixel and percentage limits, plus non-target guards,
# the content minimum width of an item with vertical text (a percentage padding
# counting as nothing in it, the pixels a calc() adds staying), a percentage
# maximum height on items with content, a stretched width that a maximum height
# does not narrow, that nested such grids are laid out a number of times that
# does not double with each level (counted in the layout profile), and that a
# grid put into or taken out of such an item afterwards changes its size.
# Last line: browser-grid-aspect-ratio-max-height-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-aspect-ratio-max-height-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-grid-aspect-ratio-max-height-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-grid-aspect-ratio-max-height.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-aspect-ratio-max-height</title>
<style>
body{margin:0;font:16px/20px monospace}
.g{display:grid;width:300px;margin-bottom:20px}
.b{width:50px;height:30px}
</style>
<div class="g" id="r1" style="height:100px"><div style="aspect-ratio:2;max-height:50%"></div></div>
<div class="g" id="r2" style="height:100px;align-items:start"><div style="aspect-ratio:2;max-height:50%"></div></div>
<div class="g" id="r3"><div style="aspect-ratio:2;max-height:50%"></div></div>
<div class="g" id="r4" style="height:100px;justify-items:start"><div style="aspect-ratio:2;max-height:50%">ab</div></div>
<div class="g" id="r5" style="height:100px"><div style="aspect-ratio:2;max-height:40px"></div></div>
<div class="g" id="r6" style="height:400px"><div style="aspect-ratio:2;min-height:50%"></div></div>
<div class="g" id="r7" style="height:100px"><div style="aspect-ratio:2;max-height:40px;min-width:100px"></div></div>
<div class="g" id="r8" style="height:100px"><div style="aspect-ratio:2;max-height:40px;width:200px"></div></div>
<div class="g" id="r9" style="height:100px"><div style="aspect-ratio:2;max-height:40px;box-sizing:border-box;padding:10px"></div></div>
<div class="g" id="r10" style="height:100px"><div style="aspect-ratio:2;min-height:80px;max-height:40px"></div></div>
<div class="g" id="r11" style="height:200px;align-items:start;justify-items:start"><div style="aspect-ratio:3/2;min-height:50%;box-sizing:border-box;padding:10px"></div></div>
<div class="g" id="r12" style="grid-template-columns:200px"><div style="aspect-ratio:1/2;max-height:40px;writing-mode:vertical-rl"><div class="b"></div></div></div>
<div class="g" id="r13" data-across style="grid-template-columns:200px;justify-items:end"><div style="aspect-ratio:1/2;max-height:40px;writing-mode:vertical-rl"><div class="b"></div></div></div>
<div class="g" id="r14" style="grid-template-columns:200px"><div style="aspect-ratio:2;max-height:40px;writing-mode:vertical-rl"><div class="b"></div></div></div>
<div class="g" id="r15" style="height:90px"><div style="aspect-ratio:2;max-height:calc(10% + 20px);justify-self:start;align-self:start"><div class="b"></div></div></div>
<div class="g" id="r16" style="height:200px"><div style="aspect-ratio:2;max-height:20%;align-self:end"><div class="k" style="height:50%"></div></div></div>
<div class="g" id="r17" style="height:200px"><div style="aspect-ratio:1/2;max-height:30%;padding:0 5%;justify-self:start;writing-mode:vertical-rl"><div class="b"></div></div></div>
<div class="g" id="r18" style="height:200px"><div style="aspect-ratio:1/2;max-height:30%;padding:0 15px;justify-self:start;writing-mode:vertical-rl"><div class="b"></div></div></div>
<div class="g" id="r19" style="height:200px"><div style="aspect-ratio:1/2;max-height:30%;box-sizing:border-box;padding:0 calc(5% + 10px);justify-self:end;align-self:start;writing-mode:vertical-rl"><div class="b"></div></div></div>
<div class="g" id="r20"><div style="aspect-ratio:2;max-height:40px;justify-self:stretch"></div></div>
<div class="g" id="r21" style="justify-items:stretch"><div style="aspect-ratio:2;max-height:40px"></div></div>
<div class="g" id="r22" style="height:100px"><div style="aspect-ratio:2;max-height:50%;justify-self:stretch"></div></div>
<div class="g" id="r23"><div style="aspect-ratio:2;max-height:40px;justify-self:stretch;box-sizing:border-box;padding:10px"></div></div>
<script>
for (const g of document.querySelectorAll('.g')) {
	const p = g.getBoundingClientRect();
	const c = g.firstElementChild.getBoundingClientRect();
	const x = (c.left - p.left).toFixed(1);
	const w = c.width.toFixed(1);
	const full = x + ',' + (c.top - p.top).toFixed(1) + ',' + w + ',' + c.height.toFixed(1);
	// Some boxes are only checked across the grid: their x and width.
	console.log('AR ' + g.id + ' ' + ('across' in g.dataset ? x + ',' + w : full));
	const k = g.querySelector('.k');
	if (k) console.log('AR ' + g.id + '-child ' + k.getBoundingClientRect().height.toFixed(1));
}
</script>
PAGE

timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'AR .*' "$work/out" > "$work/actual"

# Grids nested 14 deep: a second layout at each level would take thousands of
# times as long as one, and pass the time limit.
open='<div class="g" style="height:100px"><div class="i" style="aspect-ratio:2;max-height:20%;align-self:end">'
nest=
close=
level=0
while [ "$level" -lt 14 ]; do
	nest=$nest$open
	close=$close'</div></div>'
	level=$((level + 1))
done
cat > "$work/nest.html" <<PAGE
<!DOCTYPE html><meta charset="utf-8"><title>grid-nested</title>
<style>body{margin:0;font:16px/20px monospace}.g{display:grid;width:300px}.b{width:50px;height:30px}</style>
$nest<div class="b"></div>$close
<script>
const items = document.querySelectorAll('.i');
for (const n of [0, items.length - 1]) {
	const c = items[n].getBoundingClientRect();
	console.log('AR nest' + n + ' ' + c.width.toFixed(1) + ',' + c.height.toFixed(1));
}
</script>
PAGE
timeout 10 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/nest.html" > "$work/nest.out" 2>&1
grep -o 'AR nest.*' "$work/nest.out" >> "$work/actual"

# Shapes nested round a 50x30 box, by the layouts of the innermost grid: a
# second layout at each level would make them hundreds or thousands.  No count
# at all means that the profile's lines are no longer the ones read here.
count() {
	name=$1
	levels=$2
	limit=$3
	open=$4
	close=$5
	nest=
	ends=
	level=0
	while [ "$level" -lt "$levels" ]; do
		nest=$nest$open
		ends=$ends$close
		level=$((level + 1))
	done
	cat > "$work/$name.html" <<PAGE
<!DOCTYPE html><meta charset="utf-8"><title>grid-count</title>
<style>body{margin:0;font:16px/20px monospace}.b{width:50px;height:30px}</style>
$nest<div class="b"></div>$ends
PAGE
	layouts=$(BROWSER_LAYOUT_PAR_PROFILE=1 timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/$name.html" 2>&1 |
	    awk '/^layout-profile: grid/{split($3,a,"=");c[a[2]]++;if(a[2]+0>m)m=a[2]+0}END{print c[m]+0}')
	if [ "$layouts" -gt 0 ] && [ "$layouts" -le "$limit" ]; then
		echo "AR count-$name ok"
	else
		echo "AR count-$name $layouts, not within 1..$limit"
	fi >> "$work/actual"
}
count ratio 10 40 '<div style="display:grid"><div style="aspect-ratio:2;max-height:20%">' '</div></div>'
count flex 10 1050 '<div style="display:grid"><div style="aspect-ratio:2;max-height:20%"><div style="display:flex"><div>' '</div></div></div></div>'
count self 10 75 '<div style="display:grid;aspect-ratio:2;max-height:20%">' '</div>'
count vertical 6 730 '<div style="display:grid;height:100px;writing-mode:horizontal-tb"><div style="aspect-ratio:1/2;max-height:20%;writing-mode:vertical-rl">' '</div></div>'

# An item with a ratio and a percentage maximum height, whose content becomes a
# grid, stops being one, gets one further in and loses it: it is held by the
# limit only while there is no grid in it.  Run a second time with the kept
# layouts checked against new ones.
cat > "$work/change.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>grid-changed</title>
<style>body{margin:0;font:16px/20px monospace}.g{display:grid;width:300px;height:150px}.r{aspect-ratio:2;max-height:50%}</style>
<div class="g"><div class="r" id="i"><div id="in">text</div></div></div>
<script>
const item = document.getElementById('i');
const inner = document.getElementById('in');
const report = step => {
	const r = item.getBoundingClientRect();
	console.log('AR change-' + step + ' ' + r.width.toFixed(1) + ',' + r.height.toFixed(1));
};
report('block');
inner.style.display = 'grid';
report('grid');
inner.style.display = 'block';
report('block-again');
const added = document.createElement('div');
added.style.display = 'inline-grid';
inner.appendChild(added);
report('grandchild');
added.remove();
report('removed');
</script>
PAGE
timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/change.html" > "$work/change.out" 2>&1
grep -o 'AR change.*' "$work/change.out" >> "$work/actual"
BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/change.html" > "$work/verify.out" 2>&1
grep -o 'AR change.*' "$work/verify.out" | sed 's/^AR change/AR checked-change/' >> "$work/actual"
cat > "$work/expected" <<'EXPECTED'
AR r1 0.0,0.0,150.0,75.0
AR r2 0.0,0.0,150.0,75.0
AR r3 0.0,0.0,150.0,75.0
AR r4 0.0,0.0,100.0,50.0
AR r5 0.0,0.0,80.0,40.0
AR r6 0.0,0.0,800.0,400.0
AR r7 0.0,0.0,100.0,40.0
AR r8 0.0,0.0,200.0,40.0
AR r9 0.0,0.0,80.0,40.0
AR r10 0.0,0.0,160.0,80.0
AR r11 0.0,0.0,150.0,100.0
AR r12 0.0,0.0,50.0,40.0
AR r13 150.0,50.0
AR r14 0.0,0.0,80.0,40.0
AR r15 0.0,0.0,50.0,29.0
AR r16 0.0,160.0,80.0,40.0
AR r16-child 20.0
AR r17 0.0,0.0,50.0,60.0
AR r18 0.0,0.0,80.0,60.0
AR r19 230.0,0.0,70.0,60.0
AR r20 0.0,0.0,300.0,40.0
AR r21 0.0,0.0,300.0,40.0
AR r22 0.0,0.0,300.0,75.0
AR r23 0.0,0.0,300.0,40.0
AR nest0 300.0,150.0
AR nest13 60.0,30.0
AR count-ratio ok
AR count-flex ok
AR count-self ok
AR count-vertical ok
AR change-block 150.0,75.0
AR change-grid 300.0,150.0
AR change-block-again 150.0,75.0
AR change-grandchild 300.0,150.0
AR change-removed 150.0,75.0
AR checked-change-block 150.0,75.0
AR checked-change-grid 300.0,150.0
AR checked-change-block-again 150.0,75.0
AR checked-change-grandchild 300.0,150.0
AR checked-change-removed 150.0,75.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-grid-aspect-ratio-max-height-host-test: PASS"
	exit 0
fi
echo "browser-grid-aspect-ratio-max-height-host-test: FAIL"
exit 1
