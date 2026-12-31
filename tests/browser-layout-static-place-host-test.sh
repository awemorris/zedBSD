#!/bin/sh
# Checks inline containing blocks made by will-change: filter and
# backdrop-filter (and their webkit aliases), bidirectional static positions
# of auto-positioned boxes in inline formatting contexts, and empty positioned
# inline boxes with box-decoration-break: clone and trailing spaces.
# Last line: browser-layout-static-place-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-layout-static-place-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-layout-static-place}
name=browser-layout-static-place-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; font: 16px/20px monospace; }
.c { position: relative; width: 200px; height: 120px; margin: 0; border: 0; }
i { display: inline-block; width: 20px; height: 10px; font-size: 0; vertical-align: top; }
em { position: absolute; width: 10px; height: 10px; }
em.fix { position: fixed; width: 10px; height: 10px; }
.r { position: relative; }
</style>
<div class="c" data-n="wc-filter"><i></i><span style="will-change:filter"><i></i><em style="left:0;top:0"></em></span></div>
<div class="c" data-n="wc-backdrop"><i></i><span style="will-change:backdrop-filter"><i></i><em style="left:0;top:0"></em></span></div>
<div class="c" data-n="wc-webkit-filter"><i></i><span style="will-change:-webkit-filter"><i></i><em style="left:0;top:0"></em></span></div>
<div class="c" data-n="wc-webkit-backdrop"><i></i><span style="will-change:-webkit-backdrop-filter"><i></i><em style="left:0;top:0"></em></span></div>
<div class="c" data-n="wc-filter-fixed"><i></i><span style="will-change:filter"><i></i><em class="fix" style="left:0;top:0"></em></span></div>
<div class="c" data-n="wc-backdrop-fixed"><i></i><span style="will-change:backdrop-filter"><i></i><em class="fix" style="left:0;top:0"></em></span></div>
<div class="c" data-n="wc-transform"><i></i><span style="will-change:transform"><i></i><em style="left:0;top:0"></em></span></div>
<div class="c" data-n="bidi-rtl-ltr-end" dir="rtl"><span dir="ltr"><i></i><i></i><em></em></span></div>
<div class="c" data-n="bidi-ltr-rtl-end"><span dir="rtl"><i></i><i></i><em></em></span></div>
<div class="c" data-n="bidi-rtl-plain" dir="rtl"><i></i><i></i><em></em></div>
<div class="c" data-n="bidi-rtl-ltr-mid" dir="rtl"><i></i><span dir="ltr"><i></i><em></em><i></i></span><i></i></div>
<div class="c" data-n="bidi-ltr-rtl-mid"><i></i><span dir="rtl"><i></i><em></em><i></i></span><i></i></div>
<div class="c" data-n="bidi-rtl-ltr-start" dir="rtl"><i></i><span dir="ltr"><em></em><i></i></span></div>
<div class="c" data-n="bidi-ltr-rtl-start"><i></i><span dir="rtl"><em></em><i></i></span></div>
<div class="c" data-n="bidi-rtl-ltr-rel" dir="rtl"><span dir="ltr" style="position:relative;left:5px"><i></i><i></i><em></em></span></div>
<div class="c" data-n="bidi-rtl-ltr-mixed" dir="rtl"><span dir="ltr">ABC 日本 עברית<em></em></span></div>
<div class="c" data-n="bidi-ltr-rtl-mixed"><span dir="rtl">ABC 日本 עברית<em></em></span></div>
<div class="c" data-n="bidi-ltr-rtl-inner" data-inner="1"><span dir="rtl">ABC<em></em>DEF</span></div>
<div class="c" data-n="bidi-rtl-ltr-inner" data-inner="1" dir="rtl"><span dir="ltr">אבג<em></em>דהו</span></div>
<div class="c" data-n="empty-clone-end"><i></i><span style="box-decoration-break:clone;padding:0 5px"><i style="width:100px"></i><i style="width:100px"></i><span class="r"><em style="left:0;top:0"></em></span></span></div>
<div class="c" data-n="empty-clone-mid"><i></i><span style="box-decoration-break:clone;padding:0 5px"><i style="width:100px"></i><span class="r"><em style="left:0;top:0"></em></span><i style="width:100px"></i></span></div>
<div class="c" data-n="empty-clone-start"><i></i><span style="box-decoration-break:clone;padding:0 5px"><span class="r"><em style="left:0;top:0"></em></span><i style="width:100px"></i><i style="width:100px"></i></span></div>
<div class="c" data-n="empty-trailing-space" style="width:50px"><i></i><i></i> <span class="r"><em style="left:0;top:0"></em></span><i></i></div>
<div class="c" data-n="empty-trailing-space-text" style="width:50px">abcd <span class="r"><em style="left:0;top:0"></em></span>efgh</div>
<div class="c" data-n="empty-space-after" style="width:50px"><i></i><i></i><span class="r"><em style="left:0;top:0"></em></span> <i></i></div>
<div class="c" data-n="empty-nospace-wrap" style="width:50px"><i></i><i></i><span class="r"><em style="left:0;top:0"></em></span><i></i></div>
<div class="c" data-n="empty-trailing-space-nested" style="width:50px"><i></i><i></i><a> <span class="r"><em style="left:0;top:0"></em></span><i></i></a></div>
<div class="c" data-n="empty-trailing-space-rtl" dir="rtl" style="width:50px"><i></i><i></i> <span class="r"><em style="left:0;top:0"></em></span><i></i></div>
<div id="sp" style="white-space:nowrap"></div>
<script>
for (const c of document.querySelectorAll('.c')) {
	const b = c.getBoundingClientRect();
	const e = c.querySelector('em');
	const r = e.getBoundingClientRect();
	if (c.dataset.inner) {
		const s = c.querySelector('span').getBoundingClientRect();
		const inside = r.left > s.left && r.right < s.right ? 'IN' : 'OUT';
		console.log('AT ' + c.dataset.n + ' ' + inside);
		continue;
	}
	const op = e.offsetParent ? (e.offsetParent === c ? 'DIV' : e.offsetParent.tagName) : 'NONE';
	console.log('AT ' + c.dataset.n + ' ' + Math.round(r.left - b.left) + ' ' + Math.round(r.top - b.top) + ' ' + op);
}
let q = 'x';
for (let i = 0; i < 3000; i++)
	q += '<span></span>';
const sp = document.getElementById('sp');
sp.innerHTML = q;
const t0 = performance.now();
void sp.offsetHeight;
const dt = performance.now() - t0;
console.log('AT empty-3000 ' + (dt < 200 ? 'fast' : 'slow-' + Math.round(dt)));
</script>
HTML

cat > "$work/want" <<'WANT'
AT wc-filter 20 0 SPAN
AT wc-backdrop 20 0 SPAN
AT wc-webkit-filter 20 0 SPAN
AT wc-webkit-backdrop 20 0 SPAN
AT wc-filter-fixed 20 0 SPAN
AT wc-backdrop-fixed 20 0 SPAN
AT wc-transform 0 0 DIV
AT bidi-rtl-ltr-end 200 0 DIV
AT bidi-ltr-rtl-end -10 0 DIV
AT bidi-rtl-plain 150 0 DIV
AT bidi-rtl-ltr-mid 160 0 DIV
AT bidi-ltr-rtl-mid 30 0 DIV
AT bidi-rtl-ltr-start 170 0 DIV
AT bidi-ltr-rtl-start 20 0 DIV
AT bidi-rtl-ltr-rel 205 0 SPAN
AT bidi-rtl-ltr-mixed 200 0 DIV
AT bidi-ltr-rtl-mixed -10 0 DIV
AT bidi-ltr-rtl-inner IN
AT bidi-rtl-ltr-inner IN
AT empty-clone-end 105 20 SPAN
AT empty-clone-mid 125 0 SPAN
AT empty-clone-start 25 0 SPAN
AT empty-trailing-space 0 20 SPAN
AT empty-trailing-space-text 0 20 SPAN
AT empty-space-after 40 0 SPAN
AT empty-nospace-wrap 40 0 SPAN
AT empty-trailing-space-nested 0 20 SPAN
AT empty-trailing-space-rtl 50 20 SPAN
AT empty-3000 fast
WANT

check_output() {
	awk '
	NR == FNR { want[FNR] = $0; wanted = FNR; next }
	{
		seen = FNR
		bad = split(want[FNR], part, " ") != NF
		for (i = 1; i <= NF && !bad; i++) {
			if ($i ~ /^-?[0-9]+$/ && part[i] ~ /^-?[0-9]+$/) {
				tol = (i == 4) ? 2 : 0
				bad = $i - part[i] > tol || part[i] - $i > tol
			} else {
				bad = $i != part[i]
			}
		}
		if (bad) {
			print "want " want[FNR]
			print "got  " $0
			failed = 1
		}
	}
	END {
		if (seen != wanted) {
			print "lines: want " wanted ", got " seen + 0
			failed = 1
		}
		exit failed
	}' "$work/want" "$1"
}

failed=0
for mode in single threads; do
	if [ "$mode" = "threads" ]; then
		BROWSER_LAYOUT_PARALLEL=on BROWSER_LAYOUT_THREADS=4 BROWSER_LAYOUT_GRAIN=0 timeout 60 "$browser" --run --threads "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	else
		BROWSER_LAYOUT_PARALLEL=0 timeout 60 "$browser" --run "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	fi
	grep -o 'AT .*' "$work/out-$mode" > "$work/got-$mode"
	if ! check_output "$work/got-$mode"; then
		echo "mismatch in mode=$mode"
		failed=1
	fi
done

if [ "$failed" -eq 0 ] && cmp -s "$work/got-single" "$work/got-threads"; then
	echo "$name: PASS"
	exit 0
fi
if ! cmp -s "$work/got-single" "$work/got-threads"; then
	echo "single vs threads differ:"
	diff -u "$work/got-single" "$work/got-threads"
fi
echo "$name: FAIL"
exit 1
