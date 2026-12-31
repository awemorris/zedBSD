#!/bin/sh
# Checks the min-content width of a block of blocks, which is the widest of its
# children's: in a page whose body is a grid or a flex container of a side and
# a main column of many rows, a small change does not lay out all the rows
# again for the width of their column; and the widths such a column takes are right for children with
# margins, frames, limits, floats, columns, quirks and a writing mode.
# The widths expected are those of Chromium 156.
# Last line: browser-min-content-blocks-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-min-content-blocks-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-min-content-blocks-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
work=${1:-$root/build/tmp/$name}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
: > "$work/actual"

# The time of the change of a row in a column that takes its min-content width, against that in one that does not: a few times it when all the rows are laid out for the width.
shell() {
	cat > "$work/$1.html" <<PAGE
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0}.w{$2}.m{$3}.p>.m{$4}li{display:flex}li b{flex:1;min-width:0}</style>
<div class="w"><div>side</div><div class="m"><div><ul></ul></div></div></div>
<script>
const wrap = document.querySelector('.w'), list = document.querySelector('ul'), took = [[], []];
list.innerHTML = '<li><span>a row</span><b>some <a href="#">link</a> and words that go on for a while</b><button>x</button></li>'.repeat(600);
document.body.offsetHeight;
for (let i = 0; i < 42; i++) {
	if (i % 21 === 0) { wrap.classList.toggle('p'); document.body.offsetHeight; }
	list.children[50 + i].firstChild.firstChild.data = 'row ' + i;
	const from = performance.now();
	document.body.offsetHeight;
	took[wrap.classList.contains('p') ? 0 : 1].push(performance.now() - from);
}
const middle = list => list.sort((a, b) => a - b)[10];
console.log('SHELL ' + (middle(took[1]) < 3 * middle(took[0]) ? 'ok' : 'slow ' + took.map(middle)));
</script>
PAGE
	timeout 60 "$browser" --run --threads --settle-ms=3000 "$work/$1.html" 2>&1 | grep -o 'SHELL .*' | sed "s/^/$1 /" >> "$work/actual"
}
shell grid 'display:grid;grid-template-columns:200px 1fr' '' 'min-width:0'
shell flex 'display:flex' 'flex:1' 'min-width:0'

# The widths of columns as narrow as they go, in a standard page and a quirks one.
cat > "$work/widths.inc" <<'PAGE'
<meta charset="utf-8"><style>
body{margin:0;font:16px/20px monospace}.g{display:grid;grid-template-columns:min-content;width:0}i{display:block;width:30px;height:9px}
</style>
<div class="g"><div><p>ab</p><div><i></i></div></div></div>
<div class="g"><div><div style="margin:0 7px 0 5%;padding:0 3px;border:1px solid"><i></i></div><div><i></i></div></div></div>
<div class="g"><div style="padding:0 11px"><div style="max-width:20px"><i></i></div><div style="min-width:44px"></div></div></div>
<div class="g"><div><div style="margin-left:-10px"><i></i></div></div></div>
<div class="g"><div><i style="float:left"></i><i style="float:left"></i><div><i></i></div></div></div>
<div class="g"><div style="columns:2;column-gap:10px"><div><i></i></div></div></div>
<div class="g"><div style="min-width:100px"><div><i></i></div></div></div>
<div class="g"><div><div style="writing-mode:vertical-rl"><i></i><i></i></div></div></div>
<div class="g"><div><div style="height:40px"><img style="height:50%" width="80" height="40"></div><div style="display:flex"><i></i><i></i></div></div></div>
<div class="g"><ul style="margin:0"><li><div><i></i></div></li></ul></div>
<div class="g" dir="rtl"><div><div style="margin:0 7px 0 9px"><i></i></div></div></div>
<div class="g"><div><div style="position:absolute"><i style="width:90px"></i></div><div style="contain:inline-size"><i></i></div></div></div>
<script>console.log('WIDTHS ' + [...document.querySelectorAll('.g')].map(e => e.firstElementChild.getBoundingClientRect().width.toFixed(1)).join(' '));</script>
PAGE
{ echo '<!DOCTYPE html>'; cat "$work/widths.inc"; } > "$work/standard.html"
cat "$work/widths.inc" > "$work/quirks.html"
for page in standard quirks; do
	timeout 60 "$browser" --run --settle-ms=300 "$work/$page.html" 2>&1 | grep -o 'WIDTHS .*' | sed "s/^/$page /" >> "$work/actual"
done

cat > "$work/expected" <<'EXPECTED'
grid SHELL ok
flex SHELL ok
standard WIDTHS 30.0 45.0 66.0 20.0 30.0 70.0 100.0 60.0 80.0 70.0 46.0 0.0
quirks WIDTHS 30.0 45.0 66.0 20.0 30.0 70.0 100.0 60.0 80.0 70.0 46.0 0.0
EXPECTED
if diff -u "$work/expected" "$work/actual"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
