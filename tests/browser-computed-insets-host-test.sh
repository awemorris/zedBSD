#!/bin/sh
# Checks getComputedStyle() resolved values for top, right, bottom and left on
# absolute, fixed, relative, sticky and static elements, including
# over-constrained insets, percentages, calc(), auto sides and mid-transition.
# Last line: browser-computed-insets-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-computed-insets-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-computed-insets}
name=browser-computed-insets-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; font: 16px/20px monospace; }
.cb { position: relative; width: 200px; height: 60px; }
.sc { overflow: auto; width: 200px; height: 60px; }
.a { position: absolute; width: 10px; height: 10px; }
.f { position: fixed; width: 10px; height: 10px; }
.r { position: relative; width: 10px; height: 10px; }
.s { position: sticky; width: 10px; height: 10px; }
.st { position: static; width: 10px; height: 10px; }
i { display: inline-block; width: 20px; height: 10px; font-size: 0; vertical-align: top; }
</style>
<div class="cb">
	<div id="abs-ltr-over" class="a" style="left:10px;right:20px;top:5px;bottom:7px"></div>
	<div id="abs-rtl-child" class="a" dir="rtl" style="left:10px;right:20px;top:5px;bottom:7px"></div>
	<div id="abs-pct" class="a" style="left:10%;right:20%;top:50%;bottom:25%"></div>
	<div id="abs-calc" class="a" style="left:calc(50% - 3px);right:calc(25% + 2px);top:calc(50% - 3px);bottom:calc(10% + 1px)"></div>
	<div id="abs-auto" class="a" style="left:10px;top:5px"></div>
	<div id="abs-trans" class="a" style="left:10px;right:20px;top:5px;bottom:7px"></div>
	<div id="rel-over" class="r" style="left:10px;right:20px;top:5px;bottom:7px"></div>
	<div id="rel-pct" class="r" style="left:10%;top:50%"></div>
	<div id="rel-calc" class="r" style="left:calc(50% - 3px);right:calc(25% + 2px);top:calc(50% - 3px)"></div>
	<div id="rel-auto" class="r"></div>
	<div id="static-keep" class="st" style="left:10px;right:20%;top:calc(50% - 3px);bottom:auto"></div>
</div>
<div class="cb" dir="rtl">
	<div id="abs-rtl-over" class="a" style="left:10px;right:20px"></div>
	<div id="abs-rtl-pct" class="a" style="left:10%;right:20%"></div>
	<i></i><span style="position:relative"><i></i><i></i><i></i><em id="abs-rtl-inline" class="a" style="left:10px;right:20px"></em></span>
</div>
<div class="cb">
	<i></i><span style="position:relative" dir="rtl"><i></i><i></i><i></i><em id="abs-rtl-span" class="a" style="left:10px;right:20px"></em></span>
</div>
<div id="fix-over" class="f" style="left:10px;right:20px;top:5px;bottom:7px"></div>
<div class="sc">
	<div style="width:400px;height:200px">
		<div id="sticky-mix" class="s" style="left:10%;top:calc(50% - 3px);bottom:7px"></div>
		<div id="sticky-auto" class="s"></div>
	</div>
</div>
<script>
const tr = document.getElementById('abs-trans');
void getComputedStyle(tr).left;
tr.style.transition = 'left 1s linear -0.5s';
void getComputedStyle(tr).left;
tr.style.left = '50px';
void getComputedStyle(tr).left;
tr.getAnimations().forEach(function (a) { a.pause(); a.currentTime = 0; });

const ids = [
	'abs-ltr-over', 'abs-rtl-child', 'abs-pct', 'abs-calc', 'abs-auto',
	'abs-trans', 'abs-rtl-over', 'abs-rtl-pct', 'abs-rtl-inline', 'abs-rtl-span',
	'fix-over', 'rel-over', 'rel-pct', 'rel-calc', 'rel-auto',
	'sticky-mix', 'sticky-auto', 'static-keep'
];
for (const id of ids) {
	const s = getComputedStyle(document.getElementById(id));
	console.log('INSET ' + id + ' ' + s.left + ' | ' + s.right + ' | ' + s.top + ' | ' + s.bottom);
}
</script>
HTML

cat > "$work/want" <<'WANT'
INSET abs-ltr-over 10px | 20px | 5px | 7px
INSET abs-rtl-child 10px | 20px | 5px | 7px
INSET abs-pct 20px | 40px | 30px | 15px
INSET abs-calc 97px | 52px | 27px | 7px
INSET abs-auto 10px | 180px | 5px | 45px
INSET abs-trans 30px | 20px | 5px | 7px
INSET abs-rtl-over 10px | 20px | 0px | 50px
INSET abs-rtl-pct 20px | 40px | 0px | 50px
INSET abs-rtl-inline 10px | 20px | 0px | 10px
INSET abs-rtl-span 10px | 20px | 0px | 10px
INSET fix-over 10px | 20px | 5px | 7px
INSET rel-over 10px | 20px | 5px | 7px
INSET rel-pct 20px | -20px | 30px | -30px
INSET rel-calc 97px | 52px | 27px | -27px
INSET rel-auto 0px | 0px | 0px | 0px
INSET sticky-mix 20px | auto | 27px | 7px
INSET sticky-auto auto | auto | auto | auto
INSET static-keep 10px | 20% | calc(50% - 3px) | auto
WANT

# For abs-rtl-inline and abs-rtl-span, top/bottom depend on font height; compare only left/right on those two lines.
normalize() {
	awk '
	$2 == "abs-rtl-inline" || $2 == "abs-rtl-span" {
		print $1, $2, $3, $4, $5
		next
	}
	{ print }
	' "$1"
}

normalize "$work/want" > "$work/want-norm"
failed=0
for mode in single threads; do
	if [ "$mode" = "threads" ]; then
		BROWSER_LAYOUT_PARALLEL=on BROWSER_LAYOUT_THREADS=4 BROWSER_LAYOUT_GRAIN=0 timeout 60 "$browser" --run --threads --settle-ms=300 "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	else
		BROWSER_LAYOUT_PARALLEL=0 timeout 60 "$browser" --run --settle-ms=300 "$work/test.html" > "$work/out-$mode" 2>&1 || { echo "$name: FAIL (run $mode)"; exit 1; }
	fi
	grep -o 'INSET .*' "$work/out-$mode" > "$work/got-$mode"
	normalize "$work/got-$mode" > "$work/got-$mode-norm"
	if ! diff -u "$work/want-norm" "$work/got-$mode-norm"; then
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
