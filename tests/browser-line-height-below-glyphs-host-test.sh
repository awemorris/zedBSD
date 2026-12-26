#!/bin/sh
# Checks lines whose line-height is smaller than the glyphs: each is as tall as
# its line-height (0 for line-height: 0), one line or more, in horizontal and in
# vertical writing, with a raised or a lowered piece, in a clamped block, and
# around a box placed on a line with nothing on it.  Annotations and emphasis
# marks still add their room, on the side they are on, and the line-height moves
# the other side alone; a second line stays clear of an annotation under the first.
# Text or a picture raised off the first line's baseline leaves no more room for
# the second line's annotation than the baseline does.
# Last line: browser-line-height-below-glyphs-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-line-height-below-glyphs-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-line-height-below-glyphs-host-test: FAIL (build)"; exit 1; }
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-line-height-below-glyphs.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>line-height-below-glyphs</title>
<style>
body{margin:0;font:16px monospace}
.x{width:200px;line-height:0}
.l4{line-height:4px}
.v{writing-mode:vertical-rl;height:100px;width:auto}
.o{text-emphasis:dot;text-emphasis-position:over right}
.u{text-emphasis:dot;text-emphasis-position:under right}
rt{font-size:8px}
.e{position:relative;height:40px}
.m{display:block;position:absolute;width:2px;height:2px}
</style>
<div class="x" id="t0">a</div>
<div class="x l4" id="t4">a</div>
<div class="x" id="t01" style="line-height:.1">a</div>
<div class="x" id="t20" style="line-height:20px">a</div>
<div class="x" id="two0">a<br>b</div>
<div class="x l4" id="two4">a<br>b</div>
<div class="x" id="br0"><br></div>
<div class="x l4" id="br4"><br><br></div>
<div class="x" id="pad0"><span style="padding:0 1px"></span></div>
<div class="x v" id="v0">a</div>
<div class="x v l4" id="v4">a<br>b</div>
<div class="x" id="up0"><b style="vertical-align:4px">a</b></div>
<div class="x" id="down0"><b style="vertical-align:-4px">a</b></div>
<div class="x l4" id="clamp4" style="display:-webkit-box;-webkit-box-orient:vertical;-webkit-line-clamp:2;overflow:hidden">a<br>b<br>c</div>
<div class="x" id="ro0"><ruby>a<rt>b</rt></ruby></div>
<div class="x l4" id="ro4"><ruby>a<rt>b</rt></ruby></div>
<div class="x" id="ru0"><ruby style="ruby-position:under">a<rt>b</rt></ruby></div>
<div class="x l4" id="ru4"><ruby style="ruby-position:under">a<rt>b</rt></ruby></div>
<div class="x" id="eo0"><span class="o">a</span></div>
<div class="x l4" id="eo4"><span class="o">a</span></div>
<div class="x" id="eu0"><span class="u">a</span></div>
<div class="x l4" id="eu4"><span class="u">a</span></div>
<div class="x" id="rt0"><ruby style="ruby-position:under">a<rt>b</rt></ruby><br><i>a</i></div>
<div class="x" id="rn0">a<br><i>a</i></div>
<div class="x v" id="vo0"><ruby>a<rt>b</rt></ruby></div>
<div class="x v l4" id="vo4"><ruby>a<rt>b</rt></ruby></div>
<div class="x e" id="c0"><span><span class="m" style="align-self:center"></span></span></div>
<div class="x e" id="e0"><span><span class="m" style="align-self:end"></span></span></div>
<div class="x e l4" id="c4"><span><span class="m" style="align-self:center"></span></span></div>
<div class="x e l4" id="e4"><span><span class="m" style="align-self:end"></span></span></div>
<div class="x e" id="n4"><span style="line-height:4px"><span class="m" style="align-self:end"></span></span></div>
<script>
const box = id => document.getElementById(id).getBoundingClientRect();
const log = (id, value) => console.log('LH ' + id + ' ' + value);
for (const id of ['t0', 't4', 't01', 't20', 'two0', 'two4', 'br0', 'br4', 'pad0', 'up0', 'down0', 'clamp4'])
	log(id, box(id).height.toFixed(1));
for (const id of ['v0', 'v4'])
	log(id, box(id).width.toFixed(1));

/* An annotated line has room for its annotation, and half of what its line height grows by, on the other side. */
for (const id of ['ro', 'ru', 'eo', 'eu', 'vo']) {
	const side = id === 'vo' ? 'width' : 'height';
	const zero = box(id + '0')[side];
	log(id, (zero > 4 ? 'room' : 'no room') + ' ' + (box(id + '4')[side] - zero).toFixed(1));
}

/* The annotation under the first line moves the second one down. */
const second = id => document.querySelector('#' + id + ' i').getBoundingClientRect().top - box(id).top;
log('rt', second('rt0') - second('rn0') > 8);

/* How much farther down a first line of raised pieces puts a second, annotated one than a line of plain text does. */
const raised = {
	text: '<b style="vertical-align:14px">a</b>',
	some: '<b style="vertical-align:14px">a</b>a',
	low: '<b style="vertical-align:-14px">a</b>',
	block: '<b style="display:inline-block;vertical-align:14px">a</b>',
	image: '<img src="data:image/gif;base64,R0lGODlhAQABAIAAAAAAAP///yH5BAEAAAAALAAAAAABAAEAAAIBRAA7" style="width:9px;height:9px;vertical-align:14px">',
};
const marked = {ruby: '<ruby>a<rt>b</rt></ruby>', dot: '<span class="o">a</span>'};
const flows = {h: '', v: 'writing-mode:vertical-rl;height:100px;width:auto', s: 'writing-mode:vertical-rl;text-orientation:sideways;height:100px;width:auto'};
const measure = (flow, height, first, last) => {
	const block = document.createElement('div');
	block.className = 'x';
	block.style.cssText = flows[flow] + ';line-height:' + height;
	block.innerHTML = first + '<br>' + last;
	document.body.appendChild(block);
	const size = block.getBoundingClientRect()[flow === 'h' ? 'height' : 'width'];
	block.remove();
	return size;
};
for (const flow in flows)
	for (const mark in marked)
		for (const height of ['10px', '1'])
			log(['raised', flow, mark, height].join('-'), Object.keys(raised).filter(shape => flow !== 's' || shape !== 'image').map(shape => shape + ' ' +
			    Math.round(measure(flow, height, raised[shape], marked[mark]) - measure(flow, height, 'a', marked[mark]))).join(' '));
for (const id of ['c0', 'e0', 'c4', 'e4', 'n4'])
	log(id, (document.querySelector('#' + id + ' .m').getBoundingClientRect().top - box(id).top).toFixed(1));
</script>
PAGE
timeout 60 "$browser" --run --settle-ms=300 --width=400 --height=800 "$work/page.html" > "$work/out" 2>&1
grep -o 'LH .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
LH t0 0.0
LH t4 4.0
LH t01 1.6
LH t20 20.0
LH two0 0.0
LH two4 8.0
LH br0 0.0
LH br4 8.0
LH pad0 0.0
LH up0 4.0
LH down0 4.0
LH clamp4 8.0
LH v0 0.0
LH v4 8.0
LH ro room 2.0
LH ru room 2.0
LH eo room 2.0
LH eu room 2.0
LH vo room 2.0
LH rt true
LH raised-h-ruby-10px text 14 some 14 low 14 block 14 image 13
LH raised-h-ruby-1 text 11 some 14 low 14 block 11 image 7
LH raised-h-dot-10px text 14 some 14 low 14 block 14 image 13
LH raised-h-dot-1 text 11 some 14 low 14 block 11 image 7
LH raised-v-ruby-10px text 9 some 14 low 14 block 9 image 9
LH raised-v-ruby-1 text 6 some 14 low 14 block 6 image 3
LH raised-v-dot-10px text 9 some 14 low 14 block 9 image 9
LH raised-v-dot-1 text 6 some 14 low 14 block 6 image 3
LH raised-s-ruby-10px text 14 some 14 low 14 block 14
LH raised-s-ruby-1 text 11 some 14 low 14 block 11
LH raised-s-dot-10px text 14 some 14 low 14 block 14
LH raised-s-dot-1 text 11 some 14 low 14 block 11
LH c0 -1.0
LH e0 -2.0
LH c4 1.0
LH e4 2.0
LH n4 2.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "browser-line-height-below-glyphs-host-test: PASS"
	exit 0
fi
echo "browser-line-height-below-glyphs-host-test: FAIL"
exit 1
