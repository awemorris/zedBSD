#!/bin/sh
# Checks cross-tree flex memo reuse:
#   1. Byte-exact layout_dump equality between BROWSER_LAYOUT_MEMO_CROSS=0 and =1
#      under BROWSER_LAYOUT_PARALLEL=0, on, and shuffle.
#   2. BROWSER_LAYOUT_MEMO_VERIFY=1 with 0 aborts/mismatches across parallel modes.
#   3. 3-generation @font-face width change page (T0 -> T1 font load -> T2 width query).
#   4. 3-generation <li> marker 9 -> 10 -> 9 width change page (T0 -> T1 -> T2 -> T3 -> T4).
# Last line: browser-flex-memo-cross-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-flex-memo-cross-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-flex-memo-cross-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-flex-memo-cross.XXXXXX") || exit 1
fi

font_mono="$root/build/browser-linux/share/fonts/keiland-mono.ttf"
if [ ! -f "$font_mono" ]; then
	echo "browser-flex-memo-cross-host-test: FAIL (missing $font_mono)"
	exit 1
fi

# Page 1: nested flex containers with repeated partial mutations (menu toggle,
# paint-only color toggle, percentage height, relative/absolute children).
cat > "$work/page-multi.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>flex-memo-cross-multi</title>
<style>
body { margin: 0; font: 14px/18px sans-serif; }
.shell { display: flex; flex-direction: column; width: 420px; }
.bar { display: flex; flex-direction: row; gap: 8px; }
.menu { display: flex; flex-direction: column; width: 120px; }
.main { display: flex; flex-direction: row; flex: 1; gap: 10px; }
.col { display: flex; flex-direction: column; flex: 1; gap: 6px; }
.card { display: flex; flex-direction: column; border: 1px solid #444; padding: 6px; position: relative; }
.card-row { display: flex; flex-direction: row; gap: 4px; }
.badge { position: absolute; right: 2px; top: 2px; width: 14px; height: 14px; }
.pct-wrap { display: flex; flex-direction: column; height: 80px; }
.pct-inner { height: 50%; }
</style>
<div class="shell" id="shell">
	<div class="bar">
		<div class="menu" id="menu"><div>item-0</div></div>
		<div class="main">
			<div class="col">
				<div class="card"><div class="card-row"><div>alpha beta gamma</div><div>delta</div></div><div class="badge">!</div></div>
				<div class="card" id="paint-card"><div>unchanged text line one and two</div></div>
				<div class="pct-wrap"><div class="pct-inner">fifty percent</div></div>
			</div>
			<div class="col">
				<div class="card"><div class="card-row"><div>epsilon zeta</div><div>eta theta</div></div></div>
				<div class="card"><div>another nested flex item with wrapping words here</div></div>
			</div>
		</div>
	</div>
</div>
<script>
const menu = document.getElementById('menu');
const paintCard = document.getElementById('paint-card');
const shell = document.getElementById('shell');
for (let i = 1; i <= 6; i++) {
	const d = document.createElement('div');
	d.textContent = 'item-' + i;
	menu.appendChild(d);
	if (i === 3)
		paintCard.style.color = 'rgb(20, 40, 60)';
	if (i === 5)
		shell.style.width = '360px';
	void shell.getBoundingClientRect().height;
}
console.log('MULTI ' + Math.round(shell.getBoundingClientRect().height));
</script>
PAGE

# Page 2 (3-generation A): @font-face (FontFace) loads mid-way changing glyph
# widths, then next tree queries a different width and returns to original width.
cp "$font_mono" "$work/mono.ttf" || exit 1
cat > "$work/page-font-3gen.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>flex-memo-cross-font-3gen</title>
<style>
body { margin: 0; }
.outer { display: flex; flex-direction: column; width: 120px; font-family: TestFace, sans-serif; font-size: 16px; line-height: 20px; }
</style>
<div class="outer" id="outer">
	<div id="target">iiiiiiiiii iiiiiiiiii</div>
</div>
<script>
onload = function () {
	const outer = document.getElementById('outer');
	const target = document.getElementById('target');
	const h0 = Math.round(target.getBoundingClientRect().height);
	const face = new FontFace('TestFace', 'url(mono.ttf)');
	document.fonts.add(face);
	face.load().then(function () {
		outer.style.width = '300px';
		const h1 = Math.round(target.getBoundingClientRect().height);
		outer.style.width = '120px';
		const h2 = Math.round(target.getBoundingClientRect().height);
		console.log('FONT3GEN ' + h0 + ' ' + h1 + ' ' + h2);
	});
};
</script>
PAGE

# Page 3 (3-generation B): <li> prepended so marker changes 9 -> 10 -> 9 while
# container width changes 200px -> 300px -> 200px -> 300px -> 200px.
cat > "$work/page-marker-3gen.html" <<'PAGE'
<!DOCTYPE html><meta charset="utf-8"><title>flex-memo-cross-marker-3gen</title>
<style>
body { margin: 0; font: 16px/20px monospace; }
ol { display: flex; flex-direction: column; align-items: flex-start; width: 200px; margin: 0; padding: 0; list-style-position: inside; }
li { display: list-item; }
</style>
<ol id="list">
	<li>a</li><li>b</li><li>c</li><li>d</li><li>e</li><li>f</li><li>g</li><li>h</li>
	<li id="target">ab</li>
</ol>
<script>
onload = function () {
	const list = document.getElementById('list');
	const target = document.getElementById('target');
	const w0 = Math.round(target.getBoundingClientRect().width);

	const extra = document.createElement('li');
	extra.textContent = 'z';
	list.insertBefore(extra, list.firstChild);
	list.style.width = '300px';
	const w1 = Math.round(target.getBoundingClientRect().width);

	list.style.width = '200px';
	const w2 = Math.round(target.getBoundingClientRect().width);

	list.removeChild(extra);
	list.style.width = '300px';
	const w3 = Math.round(target.getBoundingClientRect().width);

	list.style.width = '200px';
	const w4 = Math.round(target.getBoundingClientRect().width);

	console.log('MARKER3GEN ' + w0 + ' ' + w1 + ' ' + w2 + ' ' + w3 + ' ' + w4);
};
</script>
PAGE

# 1. Check dump equality (CROSS=0 vs CROSS=1) and VERIFY=1 across parallel modes.
for page in page-multi page-font-3gen page-marker-3gen; do
	BROWSER_LAYOUT_MEMO_CROSS=0 BROWSER_LAYOUT_PARALLEL=0 \
	    timeout 60 "$browser" --dump=layout --settle-ms=350 --width=500 --height=600 "$work/$page.html" \
	    > "$work/$page.dump.off" 2> "$work/$page.err.off"
	rc=$?
	if [ "$rc" -ne 0 ]; then
		echo "browser-flex-memo-cross-host-test: FAIL ($page dump off exit $rc)"
		exit 1
	fi
	for par in 0 on shuffle; do
		BROWSER_LAYOUT_MEMO_CROSS=1 BROWSER_LAYOUT_PARALLEL="$par" \
		    timeout 60 "$browser" --dump=layout --settle-ms=350 --width=500 --height=600 "$work/$page.html" \
		    > "$work/$page.dump.$par" 2> "$work/$page.err.$par"
		rc=$?
		if [ "$rc" -ne 0 ]; then
			echo "browser-flex-memo-cross-host-test: FAIL ($page dump par=$par exit $rc)"
			exit 1
		fi
		sed '/^deep memo_on/,$d' "$work/$page.dump.$par" > "$work/$page.dump.$par.base"
		if ! diff -u "$work/$page.dump.off" "$work/$page.dump.$par.base" > "$work/$page.diff.$par"; then
			echo "browser-flex-memo-cross-host-test: FAIL ($page dump mismatch par=$par)"
			head -n 30 "$work/$page.diff.$par"
			exit 1
		fi

		BROWSER_LAYOUT_MEMO_CROSS=1 BROWSER_LAYOUT_MEMO_VERIFY=1 BROWSER_LAYOUT_PARALLEL="$par" \
		    timeout 60 "$browser" --run --settle-ms=350 --width=500 --height=600 "$work/$page.html" \
		    > "$work/$page.verify.$par" 2>&1
		rc=$?
		if [ "$rc" -ne 0 ]; then
			echo "browser-flex-memo-cross-host-test: FAIL ($page verify par=$par exit $rc)"
			tail -n 20 "$work/$page.verify.$par"
			exit 1
		fi
		if grep -q "layout memo:" "$work/$page.verify.$par"; then
			echo "browser-flex-memo-cross-host-test: FAIL ($page verify memo mismatch par=$par)"
			grep "layout memo:" "$work/$page.verify.$par"
			exit 1
		fi
	done
done

# 2. Check marker 3-generation expected widths: 9. -> 48px, 10. -> 58px, back to 9. -> 48px.
BROWSER_LAYOUT_MEMO_CROSS=1 BROWSER_LAYOUT_PARALLEL=0 \
    timeout 60 "$browser" --run --settle-ms=350 --width=500 --height=600 "$work/page-marker-3gen.html" \
    > "$work/marker.run" 2>&1
marker_line=$(grep -o 'MARKER3GEN .*' "$work/marker.run" | tail -n 1)
if [ "$marker_line" != "MARKER3GEN 48 58 58 48 48" ]; then
	echo "browser-flex-memo-cross-host-test: FAIL (marker widths: $marker_line)"
	exit 1
fi

# 3. Check font 3-generation: proportional 'iiiiiiiiii iiiiiiiiii' fits on 1 line (20px) at 120px,
#    monospace wraps to 2 lines (40px) at 120px after widening to 320px (20px).
BROWSER_LAYOUT_MEMO_CROSS=1 BROWSER_LAYOUT_PARALLEL=0 \
    timeout 60 "$browser" --run --settle-ms=350 --width=500 --height=600 "$work/page-font-3gen.html" \
    > "$work/font.run" 2>&1
font_line=$(grep -o 'FONT3GEN .*' "$work/font.run" | tail -n 1)
if [ "$font_line" != "FONT3GEN 20 20 40" ]; then
	echo "browser-flex-memo-cross-host-test: FAIL (font heights: $font_line)"
	exit 1
fi

echo "browser-flex-memo-cross-host-test: PASS"
exit 0
