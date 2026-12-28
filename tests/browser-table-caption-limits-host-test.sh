#!/bin/sh
# Checks the height, the minimum and the maximum of a table with a caption in a
# column, a row, a grid and a block: the height leaves the caption out, the
# table is never cut below its rows and caption, and what follows it is placed
# under the caption as well.
# Last line: browser-table-caption-limits-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-table-caption-limits-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-table-caption-limits-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-table-caption-limits-host-test.XXXXXX") || exit 1
fi

cat > "$work/page.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>table-caption-limits</title>
<style>
*{font:10px/20px monospace}
.c{width:300px;margin-bottom:200px}
.c p{margin:0}
.v{display:flex;flex-direction:column}
table{border-spacing:2px}td{padding:1px}
.b caption{caption-side:bottom;height:30px}
</style>
<div class="c v" id="a0" data-s="height:80px"></div>
<div class="c v" id="a1" data-s="height:80px" style="height:200px"></div>
<div class="c v b" id="a2" data-s="height:80px" style="height:200px"></div>
<div class="c v" id="a3" data-s="height:50%" style="height:200px"></div>
<div class="c v b" id="a4" data-s="flex:0 0 90px" style="height:200px"></div>
<div class="c v" id="a5" data-s="flex-shrink:0;height:300px" style="height:200px"></div>
<div class="c v" id="a6" data-s="height:80px;flex:1 1 auto" style="height:200px"></div>
<div class="c v" id="a7" data-s="min-height:90px" style="height:200px"></div>
<div class="c v" id="a8" data-s="min-height:40%" style="height:200px"></div>
<div class="c v b" id="a9" data-s="max-height:70px"></div>
<div class="c v" id="b0" data-s="height:150px;max-height:120px" style="height:250px"></div>
<div class="c v" id="b1" data-s="box-sizing:border-box;height:80px;border:5px solid;padding:3px" style="height:200px"></div>
<div class="c v" id="b2" data-s="box-sizing:content-box;height:80px;border:5px solid" style="height:200px;flex-wrap:wrap"></div>
<div class="c b" id="c0" data-s="max-height:70px" style="display:flex;height:150px"></div>
<div class="c" id="c1" data-s="max-height:30%" style="display:flex;height:150px"></div>
<div class="c" id="d0" data-s="max-height:30px" style="display:grid"></div>
<div class="c b" id="d1" data-s="max-height:70px" style="display:grid;height:200px"></div>
<div class="c" id="d2" data-s="max-height:70px" style="display:grid;height:140px;align-items:center"></div>
<div class="c" id="d3" data-s="height:100%" style="display:grid;grid-template-rows:100px 1fr;height:200px"></div>
<div class="c" id="d4" data-s="height:80px;max-height:60px" style="display:grid;height:200px"></div>
<div class="c" id="d5" data-s="min-height:60%;align-self:start" style="display:grid;grid-template-rows:100px 1fr;height:200px"></div>
<div class="c" id="d6" data-s="max-height:99999999px" style="display:grid"></div>
<div class="c" id="d7" data-s="max-height:99999999px" style="display:flex;height:150px"></div>
<div class="c" id="e0" data-s="max-height:30px"></div>
<div class="c" id="e1" data-s="height:80px;max-height:60px"></div>
<div class="c" id="e2" data-s="min-height:50%" style="height:200px"></div>
<div class="c" id="e3" data-s="height:20%;min-height:50%" style="height:200px"></div>
<script>
for (const c of document.querySelectorAll('.c')) {
	c.innerHTML = '<table style="' + c.dataset.s + '"><caption>c</caption><tr><td>x</table><p>p</p>';
	const o = c.getBoundingClientRect();
	const r = [c.firstChild, c.querySelector('caption'), c.querySelector('td'), c.lastChild].map(e => {
		const q = e.getBoundingClientRect();
		return (q.top - o.top).toFixed(1) + '+' + q.height.toFixed(1);
	});
	console.log('CAP ' + c.id + ' ' + r.join(' '));
}
</script>
PAGE

BROWSER_LAYOUT_MEMO_VERIFY=1 timeout 60 "$browser" --run --width=1000 --height=800 "$work/page.html" > "$work/out" 2>&1
rc=$?
grep -o 'CAP .*' "$work/out" > "$work/actual"
cat > "$work/expected" <<'EXPECTED'
CAP a0 0.0+100.0 0.0+20.0 22.0+76.0 100.0+20.0
CAP a1 0.0+100.0 0.0+20.0 22.0+76.0 100.0+20.0
CAP a2 0.0+110.0 80.0+30.0 2.0+76.0 110.0+20.0
CAP a3 0.0+120.0 0.0+20.0 22.0+96.0 120.0+20.0
CAP a4 0.0+120.0 90.0+30.0 2.0+86.0 120.0+20.0
CAP a5 0.0+320.0 0.0+20.0 22.0+296.0 320.0+20.0
CAP a6 0.0+180.0 0.0+20.0 22.0+156.0 180.0+20.0
CAP a7 0.0+90.0 0.0+20.0 22.0+66.0 90.0+20.0
CAP a8 0.0+80.0 0.0+20.0 22.0+56.0 80.0+20.0
CAP a9 0.0+56.0 26.0+30.0 2.0+22.0 56.0+20.0
CAP b0 0.0+120.0 0.0+20.0 22.0+96.0 120.0+20.0
CAP b1 0.0+100.0 0.0+20.0 30.0+60.0 100.0+20.0
CAP b2 0.0+110.0 0.0+20.0 27.0+76.0 110.0+20.0
CAP c0 0.0+100.0 70.0+30.0 2.0+66.0 0.0+150.0
CAP c1 0.0+65.0 0.0+20.0 22.0+41.0 0.0+150.0
CAP d0 0.0+46.0 0.0+20.0 22.0+22.0 46.0+20.0
CAP d1 0.0+100.0 70.0+30.0 2.0+66.0 118.0+82.0
CAP d2 18.5+46.0 18.5+20.0 40.5+22.0 101.5+20.0
CAP d3 0.0+120.0 0.0+20.0 22.0+96.0 100.0+100.0
CAP d4 0.0+80.0 0.0+20.0 22.0+56.0 130.0+70.0
CAP d5 0.0+80.0 0.0+20.0 22.0+56.0 100.0+100.0
CAP d6 0.0+46.0 0.0+20.0 22.0+22.0 46.0+20.0
CAP d7 0.0+150.0 0.0+20.0 22.0+126.0 0.0+150.0
CAP e0 0.0+46.0 0.0+20.0 22.0+22.0 46.0+20.0
CAP e1 0.0+80.0 0.0+20.0 22.0+56.0 80.0+20.0
CAP e2 0.0+120.0 0.0+20.0 22.0+96.0 120.0+20.0
CAP e3 0.0+120.0 0.0+20.0 22.0+96.0 120.0+20.0
EXPECTED
if [ $rc -eq 0 ] && cmp -s "$work/expected" "$work/actual"; then
	echo "browser-table-caption-limits-host-test: PASS"
	exit 0
fi
diff "$work/expected" "$work/actual"
echo "browser-table-caption-limits-host-test: FAIL (exit $rc)"
exit 1
