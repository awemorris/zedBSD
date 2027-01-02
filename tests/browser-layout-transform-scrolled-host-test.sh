#!/bin/sh
# A box that its transform alone moves up and down inside a scrolled container is moved
# without a layout when what is around it cuts it or covers it, and what the container
# scrolls over, where it is scrolled to and where every box is stay what a layout makes them.
#   places: random containers, with boxes of all sorts between them and the moved one, in
#     random places of the scroll; the page is run with the layouts kept and with every
#     layout made again, and the places it tells are compared;
#   dots: three dots that go up and down in the last row of a scrolled list, where the
#     count of the layouts stays small.
# Last line: browser-layout-transform-scrolled-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-transform-scrolled-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-}
if [ -z "$work" ]; then
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-layout-transform-scrolled.XXXXXX") || exit 1
else
	mkdir -p "$work" || exit 1
fi
name=browser-layout-transform-scrolled-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

# Writes the page of the random places: its seed.
places_page() {
	cat > "$work/places-$1.html" <<HTML
<!DOCTYPE html>
<body>
<script>
let seed = $1;
HTML
	cat >> "$work/places-$1.html" <<'HTML'
/* A sequence of numbers that is the same each time. */
const random = limit => (seed = (seed * 1103515245 + 12345) % 2147483648, Math.floor(seed / 65536) % limit);
const pick = list => list[random(list.length)];
const outer = ['', 'overflow:auto', 'overflow:hidden', 'display:flex;flex-direction:column-reverse', 'direction:rtl', 'position:relative', 'writing-mode:sideways-lr'];
const around = ['', '', 'overflow:hidden', 'overflow:hidden;height:30px', 'overflow:clip', 'overflow:auto;height:40px', 'position:relative', 'transform:scale(1.5)',
	'transform:translateY(5px)', 'height:0', 'height:0;overflow:hidden', 'width:20px', 'padding:20px', 'display:flex', 'display:inline-block', 'position:relative;overflow:hidden',
	'margin-left:-50px', 'position:sticky;top:0', 'display:contents', 'height:10px;position:relative'];
const inner = ['', '', 'position:absolute', 'position:absolute;bottom:0', 'position:relative;top:5px', 'display:inline-block', 'float:left', 'position:fixed;top:5px', 'margin-bottom:10px', 'margin-top:-15px'];
const within = ['', '', 'x', 'x x x x x x x x x x x x', '<div style="height:60px;margin-top:-20px"></div>', '<p style="line-height:2px">x</p>', '<div style="position:absolute;top:80px">x</div>',
	'<div style="transform:rotate(30deg)">xxxx</div>', '<span style="position:relative;top:30px">x</span>'];
const move = () => 'translate' + pick(['Y(', 'Y(', 'Y(', '(3px,']) + (random(161) - 80) + 'px)' + pick(['', '', '', '', ' scale(3)', ' rotate(50deg)']);
const round = value => Math.round(value * 64) / 64;
for (let page = 0; page < 80; page++) {
	/* Half of them have the moved box at the very end of what is scrolled over, in boxes that cover it or not quite. */
	const last = page % 2, arounds = last ? ['padding:20px', 'height:90px', 'height:60px;padding:5px', 'transform:scale(1.5)'] : around;
	const box = document.createElement('div');
	box.style.cssText = 'width:200px;height:100px;overflow:auto;' + (last ? '' : pick(outer));
	let markup = '<div class="m" style="width:' + pick([10, 30, 250]) + 'px;height:' + pick([0, 10, 50]) + 'px;' + (last ? '' : pick(inner)) + ';transform:translateY(0)">' + pick(within) + '</div>';
	for (let i = last + random(4 - last); i > 0; i--)
		markup = '<div style="' + pick(arounds) + '">' + pick(['', 'text']) + markup + '</div>';
	box.innerHTML = '<div style="height:' + pick([20, 120, 300]) + 'px">first</div>' + markup + '<div style="height:' + (last ? 0 : pick([0, 0, 15, 200])) + 'px"></div>';
	document.body.replaceChildren(box);
	const moved = box.querySelector('.m'), all = [box, ...box.querySelectorAll('*')];
	box.scrollTop = last ? 10000 : pick([1, 50, 10000, 10000, -50, -10000]);
	for (let step = 0; step < 12; step++) {
		moved.style.transform = move();
		const places = all.map(element => { const at = element.getBoundingClientRect(); return [at.x, at.y, at.width, at.height].map(round).join(','); });
		console.log('place ' + page + ' ' + step + ' ' + box.scrollHeight + ' ' + round(box.scrollTop) + ' ' + places.join(' '));
	}
}
console.log('done');
</script>
HTML
}

# Writes the page of the dots.
cat > "$work/dots.html" <<'HTML'
<!DOCTYPE html>
<style>
#list { width: 300px; height: 200px; overflow-y: auto }
.row { height: 24px; padding: 8px }
.dot { display: block; float: left; width: 6px; height: 6px; margin: 9px 2px; background: gray; transform: translateY(0) }
</style>
<div id="list"></div>
<script>
const list = document.getElementById('list');
list.innerHTML = '<div class="row">text</div>'.repeat(30) + '<div class="row"><span class="dot"></span><span class="dot"></span><span class="dot"></span></div>';
list.scrollTop = 10000;
const dots = [...document.querySelectorAll('.dot')];
for (let i = 0; i < 200; i++) {
	dots.forEach((dot, index) => dot.style.transform = 'translateY(' + (4 * Math.sin((i + 3 * index) / 5)).toFixed(3) + 'px)');
	list.getBoundingClientRect();
}
console.log('done');
</script>
HTML

# Runs a page with the layouts kept (on) or made again each time (off); what it tells goes to PAGE.MODE.told.
run() {
	BROWSER_LAYOUT_CACHE=$2 BROWSER_LAYOUT_CACHE_STATS=1 timeout 300 "$browser" --run --width=800 --height=600 "$work/$1.html" >"$work/$1.$2.log" 2>&1
	sed -n 's/.*\(place [0-9].*\)$/\1/p' "$work/$1.$2.log" >"$work/$1.$2.told"
	grep -q 'done$' "$work/$1.$2.log" || { echo "$name: $1 did not end"; failed=1; }
}
failed=0
for seed in 1 2 3 4 5 6 7 8; do
	places_page $seed
	run "places-$seed" on
	run "places-$seed" off
	lines=$(wc -l <"$work/places-$seed.on.told")
	[ "$lines" -eq 960 ] || { echo "$name: $lines steps told"; failed=1; }
	cmp "$work/places-$seed.on.told" "$work/places-$seed.off.told" || failed=1
done

# The dots: a layout for the list, and none for their moves.
run dots on
layouts=$(sed -n 's/^layout-cache:.* layouts=\([0-9]*\).*/\1/p' "$work/dots.on.log" | tail -1)
echo "$name: layouts for 200 moves of the dots ${layouts:-none}"
[ "${layouts:-999}" -le 10 ] || failed=1
if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
	exit 1
fi
