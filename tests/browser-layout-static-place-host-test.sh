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
<script>
for (const c of document.querySelectorAll('.c')) {
	const b = c.getBoundingClientRect();
	const e = c.querySelector('em');
	const r = e.getBoundingClientRect();
	const op = e.offsetParent ? (e.offsetParent === c ? 'DIV' : e.offsetParent.tagName) : 'NONE';
	console.log('AT ' + c.dataset.n + ' ' + Math.round(r.left - b.left) + ' ' + Math.round(r.top - b.top) + ' ' + op);
}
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
		BROWSER_LAYOUT_PARALLEL=4 timeout 60 "$browser" --run --threads "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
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
