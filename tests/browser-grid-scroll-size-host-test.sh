#!/bin/sh
# Checks what a grid that scrolls scrolls over (layout/grid.c, layout/scroll.c): all of its tracks with its padding around
# them, also where the items are smaller than their tracks, where no item is, and where the tracks are centered, and no
# more than that when the tracks fit; that the items still count where they reach out of the tracks, and that the size
# follows the template and stays the same while the grid is scrolled.  On the Linux host, no other site.
# Last line: browser-grid-scroll-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-grid-scroll-size-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-grid-scroll-size}
name=browser-grid-scroll-size-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

# Each case: the grid's own style, its items, and a change made after it was scrolled to the end.
cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><style>
body{margin:0}
.s{display:grid;overflow:auto;width:200px;height:100px;box-sizing:border-box;scrollbar-width:none}
.i{width:20px;height:20px}
</style><body><script>
var i = '<div class=i></div>';
function go(name, css, items, change) {
	var s = document.createElement('div');
	s.className = 's';
	s.style.cssText = css;
	s.innerHTML = items;
	document.body.appendChild(s);
	s.scrollLeft = s.scrollTop = 9999;
	if (change) change(s);
	console.log(name + ' ' + s.scrollWidth + 'x' + s.scrollHeight + ' at ' + s.scrollLeft + ',' + s.scrollTop);
}
go('columns', 'grid-template-columns:repeat(5,100px)', i + i + i + i + i);
go('centered-items', 'grid-template-columns:repeat(5,100px);justify-items:center', i + i + i + i + i);
go('padding', 'grid-template-columns:repeat(5,100px);padding:10px', i + i + i + i + i);
go('no-item-there', 'grid-template-columns:repeat(5,100px)', i);
go('no-item', 'grid-template-columns:repeat(5,100px)', '');
go('nothing', '', '');
go('rows', 'grid-template-rows:80px 80px;align-items:start;padding:10px', i + i);
go('made-rows', 'grid-auto-rows:80px;padding:5px 7px 9px 11px', i + i);
go('made-columns', 'grid-auto-flow:column;grid-auto-columns:80%;gap:10px', i + i + i);
go('centered', 'grid-template-columns:repeat(3,100px);justify-content:center', i);
go('at-the-end', 'grid-template-columns:repeat(3,100px);justify-content:end', i);
go('rows-centered', 'grid-template-rows:100px 100px;align-content:center;padding:10px', i);
go('right-to-left', 'grid-template-columns:repeat(5,100px);direction:rtl', i, function (s) { s.scrollLeft = -9999; });
go('fits', 'grid-template-columns:50px;padding:10px', i);
go('emptied-repeat', 'grid-template-columns:repeat(auto-fit,90px) 300px;gap:10px', i);
go('item-past', 'grid-template-columns:repeat(3,100px)', '<div style="width:450px;height:150px"></div>');
go('item-margin', 'grid-template-columns:100px', '<div style="width:80px;height:150px;margin:0 130px 30px 0"></div>');
go('hidden', 'grid-template-columns:repeat(5,100px);overflow:hidden', i);
go('visible', 'grid-template-columns:repeat(5,100px);overflow:visible', i);
go('scrolled', 'grid-template-columns:repeat(5,100px);grid-template-rows:80px 80px', i, function (s) {
	s.scrollLeft = 120;
	s.scrollTop = 30;
	s.firstChild.style.height = '30px';
});
go('fewer', 'grid-template-columns:repeat(5,100px)', i, function (s) { s.style.gridTemplateColumns = 'repeat(3,100px)'; });
go('no-more-a-grid', 'grid-template-columns:repeat(5,100px)', i, function (s) { s.style.display = 'block'; });
</script>
PAGE
cat > "$work/wanted" <<'WANTED'
columns 500x100 at 300,0
centered-items 500x100 at 300,0
padding 520x100 at 320,0
no-item-there 500x100 at 300,0
no-item 500x100 at 300,0
nothing 200x100 at 0,0
rows 200x180 at 0,80
made-rows 200x174 at 0,74
made-columns 500x100 at 300,0
centered 250x100 at 50,0
at-the-end 200x100 at 0,0
rows-centered 200x160 at 0,60
right-to-left 500x100 at -300,0
fits 200x100 at 0,0
emptied-repeat 400x100 at 200,0
item-past 450x150 at 250,50
item-margin 200x180 at 0,80
hidden 500x100 at 300,0
visible 200x100 at 0,0
scrolled 500x160 at 120,30
fewer 300x100 at 100,0
no-more-a-grid 200x100 at 0,0
WANTED

# The page's lines are the ones wanted.
TMPDIR=$work timeout 60 "$browser" --run --settle-ms=300 "$work/page.html" > "$work/out" 2> "$work/err"
grep ' at ' "$work/out" > "$work/got"
if cmp -s "$work/wanted" "$work/got"; then
	echo "$name: PASS"
	exit 0
fi
diff "$work/wanted" "$work/got"
echo "$name: FAIL"
exit 1
