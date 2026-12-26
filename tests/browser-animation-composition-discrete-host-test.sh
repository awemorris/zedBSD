#!/bin/sh
# Verifies animation-composition: add and accumulate across non-interpolable
# keyframe pairs (discrete fallback) for background-size, mask-size, and
# general properties, while keeping non-addable pairs on replace semantics.
# Last line: browser-animation-composition-discrete-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-animation-composition-discrete-host-test.sh
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-animation-composition-discrete-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=$(mktemp -d "$root/build/tmp/browser-anim-comp-discrete.XXXXXX") || exit 1
failures=0

cat <<'HTML' > "$work/test.html"
<!DOCTYPE html><meta charset=utf-8>
<style>
@keyframes k-zi { from { z-index: 10; } to { z-index: auto; } }
@keyframes k-zi-rev { from { z-index: auto; } to { z-index: 10; } }
@keyframes k-w { from { width: 10px; } to { width: auto; } }
@keyframes k-ml { from { margin-left: 10px; } to { margin-left: auto; } }
@keyframes k-mw { from { max-width: 10px; } to { max-width: none; } }
@keyframes k-cc { from { column-count: 2; } to { column-count: auto; } }
@keyframes k-cp { from { clip-path: circle(10px); } to { clip-path: inset(10px); } }
@keyframes k-cp-none { from { clip-path: circle(10px); } to { clip-path: none; } }
@keyframes k-bg { from { background-size: 13px auto; } to { background-size: auto 20px; } }
@keyframes k-bg-rev { from { background-size: auto 20px; } to { background-size: 13px auto; } }
@keyframes k-mask { from { mask-size: 13px auto; } to { mask-size: auto 20px; } }
@keyframes k-mask-rev { from { mask-size: auto 20px; } to { mask-size: 13px auto; } }
@keyframes k-persp { from { perspective: 10px; } to { perspective: none; } }
.box { width: 200px; }
.item { position: relative; }
</style>
<div class="box" id="root"></div>
<script>
onload = function() {
  var img = 'linear-gradient(red, blue)';
  var cases = [
    ['zi_add', 'z-index', 'z-index: 20', 'k-zi', 'add'],
    ['zi_acc', 'z-index', 'z-index: 20', 'k-zi', 'accumulate'],
    ['zi_rev_add', 'z-index', 'z-index: 20', 'k-zi-rev', 'add'],
    ['w_add', 'width', 'width: 20px', 'k-w', 'add'],
    ['w_acc', 'width', 'width: 20px', 'k-w', 'accumulate'],
    ['ml_add', 'margin-left', 'width: 50px; margin-right: 0px; margin-left: 7px', 'k-ml', 'add'],
    ['ml_acc', 'margin-left', 'width: 50px; margin-right: 0px; margin-left: 7px', 'k-ml', 'accumulate'],
    ['mw_add', 'max-width', 'max-width: 70px', 'k-mw', 'add'],
    ['mw_acc', 'max-width', 'max-width: 70px', 'k-mw', 'accumulate'],
    ['cc_add', 'column-count', 'column-count: 3', 'k-cc', 'add'],
    ['cc_acc', 'column-count', 'column-count: 3', 'k-cc', 'accumulate'],
    ['cp_add', 'clip-path', 'clip-path: circle(20px)', 'k-cp', 'add'],
    ['cp_acc', 'clip-path', 'clip-path: circle(20px)', 'k-cp', 'accumulate'],
    ['bg_add', 'background-size', 'background-image: ' + img + '; background-size: 36px auto', 'k-bg', 'add'],
    ['bg_acc', 'background-size', 'background-image: ' + img + '; background-size: 36px auto', 'k-bg', 'accumulate'],
    ['bg_rev_add', 'background-size', 'background-image: ' + img + '; background-size: 36px auto', 'k-bg-rev', 'add'],
    ['mask_add', 'mask-size', 'mask-image: ' + img + '; mask-size: 36px auto', 'k-mask', 'add'],
    ['mask_acc', 'mask-size', 'mask-image: ' + img + '; mask-size: 36px auto', 'k-mask', 'accumulate'],
    ['mask_rev_add', 'mask-size', 'mask-image: ' + img + '; mask-size: 36px auto', 'k-mask-rev', 'add'],
    ['persp_add', 'perspective', 'perspective: 30px', 'k-persp', 'add'],
    ['persp_acc', 'perspective', 'perspective: 30px', 'k-persp', 'accumulate'],
    ['nonadd_bg_cover', 'background-size', 'background-image: ' + img + '; background-size: cover', 'k-bg', 'add'],
    ['nonadd_mask_cover', 'mask-size', 'mask-image: ' + img + '; mask-size: cover', 'k-mask', 'add'],
    ['nonadd_zi_auto', 'z-index', 'z-index: auto', 'k-zi', 'add'],
    ['nonadd_cp_mismatch', 'clip-path', 'clip-path: inset(20px)', 'k-cp-none', 'add'],
    ['nonadd_mw_none', 'max-width', 'max-width: none', 'k-mw', 'add']
  ];
  cases.forEach(function(c) {
    ['-0.25s', '-0.75s'].forEach(function(d) {
      var el = document.createElement('div');
      el.className = 'item';
      el.style.cssText = c[2] + '; animation: ' + c[3] + ' 1s linear ' + d + ' paused both; animation-composition: ' + c[4];
      root.appendChild(el);
      var v = getComputedStyle(el).getPropertyValue(c[1]);
      console.log('CASE ' + c[0] + '_' + (d === '-0.25s' ? '25' : '75') + ' = ' + v);
    });
  });
};
</script>
HTML

cat <<'EXP' > "$work/expected.txt"
CASE zi_add_25 = 30
CASE zi_add_75 = auto
CASE zi_acc_25 = 30
CASE zi_acc_75 = auto
CASE zi_rev_add_25 = auto
CASE zi_rev_add_75 = 30
CASE w_add_25 = 30px
CASE w_add_75 = 200px
CASE w_acc_25 = 30px
CASE w_acc_75 = 200px
CASE ml_add_25 = 17px
CASE ml_add_75 = 150px
CASE ml_acc_25 = 17px
CASE ml_acc_75 = 150px
CASE mw_add_25 = 80px
CASE mw_add_75 = none
CASE mw_acc_25 = 80px
CASE mw_acc_75 = none
CASE cc_add_25 = 5
CASE cc_add_75 = auto
CASE cc_acc_25 = 5
CASE cc_acc_75 = auto
CASE cp_add_25 = circle(30px)
CASE cp_add_75 = inset(10px)
CASE cp_acc_25 = circle(30px)
CASE cp_acc_75 = inset(10px)
CASE bg_add_25 = 49px auto
CASE bg_add_75 = auto 20px
CASE bg_acc_25 = 49px auto
CASE bg_acc_75 = auto 20px
CASE bg_rev_add_25 = auto 20px
CASE bg_rev_add_75 = 49px auto
CASE mask_add_25 = 49px auto
CASE mask_add_75 = auto 20px
CASE mask_acc_25 = 49px auto
CASE mask_acc_75 = auto 20px
CASE mask_rev_add_25 = auto 20px
CASE mask_rev_add_75 = 49px auto
CASE persp_add_25 = 40px
CASE persp_add_75 = none
CASE persp_acc_25 = 40px
CASE persp_acc_75 = none
CASE nonadd_bg_cover_25 = 13px auto
CASE nonadd_bg_cover_75 = auto 20px
CASE nonadd_mask_cover_25 = 13px auto
CASE nonadd_mask_cover_75 = auto 20px
CASE nonadd_zi_auto_25 = 10
CASE nonadd_zi_auto_75 = auto
CASE nonadd_cp_mismatch_25 = circle(10px)
CASE nonadd_cp_mismatch_75 = none
CASE nonadd_mw_none_25 = 10px
CASE nonadd_mw_none_75 = none
EXP

for mode in "" "--threads"; do
	label=${mode:-single}
	timeout 60 "$browser" --run --settle-ms=600 $mode ${BROWSER_FONT:+"--font=$BROWSER_FONT"} "$work/test.html" 2>&1 | sed -n 's/.*\(CASE .*\)/\1/p' > "$work/got-$label.txt"
	if ! diff -u "$work/expected.txt" "$work/got-$label.txt"; then
		echo "FAIL: mode=$label"
		failures=$((failures + 1))
	fi
done

if [ "$failures" -eq 0 ]; then
	echo "browser-animation-composition-discrete-host-test: PASS"
	exit 0
fi
echo "browser-animation-composition-discrete-host-test: FAIL"
exit 1
