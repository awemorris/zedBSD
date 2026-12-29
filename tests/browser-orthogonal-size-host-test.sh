#!/bin/sh
# Checks intrinsic sizing of containers holding orthogonal block children
# (horizontal-tb inside vertical-rl and vertical-rl inside horizontal-tb),
# including padding/border/margin, inline-block, min-content, and flex items.
# Last line: browser-orthogonal-size-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-orthogonal-size-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-orthogonal-size}
name=browser-orthogonal-size-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; font: 16px/20px monospace; }
p { margin: 0; width: 20px; height: 10px; }
.v { writing-mode: vertical-rl; float: left; clear: left; }
.vb { writing-mode: vertical-rl; clear: left; }
.h { writing-mode: horizontal-tb; }
.fh { writing-mode: horizontal-tb; float: left; clear: left; }
.iv { writing-mode: vertical-rl; }
</style>
<div class="v" data-n="v-mixed"><p></p><div class="h"><p></p></div></div>
<div class="v" data-n="v-only"><div class="h"><p></p></div></div>
<div class="v" data-n="v-two"><p></p><div class="h"><p></p><p></p></div></div>
<div class="v" data-n="v-fixedw"><p></p><div class="h" style="width:30px"><p></p></div></div>
<div class="v" data-n="v-fixedh" style="height:50px"><p></p><div class="h"><p></p></div></div>
<div class="v" data-n="v-inline-block" style="display:inline-block"><p></p><div class="h"><p></p></div></div>
<div class="vb" data-n="v-block"><p></p><div class="h"><p></p></div></div>
<div class="v" data-n="v-pad-margin"><p></p><div class="h" style="padding:3px 7px;border:2px solid;margin:4px 10px"><p></p></div></div>
<div class="v" data-n="v-min-content" style="height:min-content"><p></p><div class="h"><p></p></div></div>
<div class="v" data-n="v-text" data-check="ge">ab<div class="h">cd</div></div>
<div class="fh" data-n="h-vchild-one"><p></p><div class="iv"><p></p></div></div>
<div class="fh" data-n="h-vchild-two"><div class="iv"><p></p><p></p></div></div>
<div class="v" data-n="v-flex" style="display:inline-flex"><p></p><div class="h"><p></p></div></div>
<script>
for (const el of document.querySelectorAll('[data-n]')) {
	const r = el.getBoundingClientRect();
	const c = el.querySelector('.h, .iv');
	const cr = c.getBoundingClientRect();
	if (el.dataset.check === 'ge') {
		const ok = Math.round(r.height) >= Math.round(cr.height) ? 'OK' : 'SHORT-' + Math.round(r.height) + '<' + Math.round(cr.height);
		console.log('ORTH ' + el.dataset.n + ' ' + ok);
		continue;
	}
	console.log('ORTH ' + el.dataset.n + ' ' + Math.round(r.width) + 'x' + Math.round(r.height) + ' ' + Math.round(cr.width) + 'x' + Math.round(cr.height));
}
</script>
HTML

cat > "$work/want" <<'WANT'
ORTH v-mixed 40x10 20x10
ORTH v-only 20x10 20x10
ORTH v-two 40x20 20x20
ORTH v-fixedw 50x10 30x10
ORTH v-fixedh 40x50 20x10
ORTH v-inline-block 40x10 20x10
ORTH v-block 40x10 20x10
ORTH v-pad-margin 78x28 38x20
ORTH v-min-content 40x10 20x10
ORTH v-text OK
ORTH h-vchild-one 20x20 20x10
ORTH h-vchild-two 40x10 40x10
ORTH v-flex 20x20 20x10
WANT

failed=0
for mode in single threads verify; do
	if [ "$mode" = "threads" ]; then
		BROWSER_LAYOUT_PARALLEL=on BROWSER_LAYOUT_THREADS=4 BROWSER_LAYOUT_GRAIN=0 timeout 60 "$browser" --run --threads "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	elif [ "$mode" = "verify" ]; then
		BROWSER_LAYOUT_MEMO_VERIFY=1 BROWSER_LAYOUT_PARALLEL=0 timeout 60 "$browser" --run "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	else
		BROWSER_LAYOUT_PARALLEL=0 timeout 60 "$browser" --run "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	fi
	grep -o 'ORTH .*' "$work/out-$mode" > "$work/got-$mode"
	if ! diff -u "$work/want" "$work/got-$mode"; then
		echo "mismatch in mode=$mode"
		failed=1
	fi
done

if [ "$failed" -eq 0 ] && cmp -s "$work/got-single" "$work/got-threads" && cmp -s "$work/got-single" "$work/got-verify"; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
