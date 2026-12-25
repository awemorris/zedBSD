#!/bin/sh
# Checks <hr> UA defaults (color:gray, margin-inline:auto, overflow:hidden,
# unicode-bidi:isolate), presentational hints (width, size, align, color,
# noshade), author overrides (margin:0, border:0, height), <hr> inside flex
# containers, post-render single dynamic mutations, and the shades painted.
# Last line: browser-hr-hints-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-hr-hints-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-hr-hints}
name=browser-hr-hints-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

failed=0

run_js_check() {
	label=$1
	want=$2
	out="$work/$label.out"
	timeout 60 "$browser" --run --settle-ms=400 "$work/$label.html" > "$out" 2>&1 || {
		echo "FAIL $label (run)"
		failed=1
		return
	}
	got=$(grep '^CHK ' "$out" | tr '\n' '|' | sed 's/|$//')
	if [ "$got" = "$want" ]; then
		echo "PASS $label"
	else
		echo "FAIL $label"
		echo "  want: $want"
		echo "  got:  $got"
		failed=1
	fi
}

# 1. UA defaults and width/align hints.
cat > "$work/ua-width-align.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}#w{width:400px}</style><div id=w>
<hr id=h0>
<hr id=h1 width=100>
<hr id=h2 width=0>
<hr id=h3 width=100 align=left>
<hr id=h4 width=100 align=right>
<hr id=h5 width=100 align=middle>
<hr id=h6 width=100 style="margin:0">
</div><script>
for (const id of ['h0','h1','h2','h3','h4','h5','h6']) {
	const e = document.getElementById(id), r = e.getBoundingClientRect(), c = getComputedStyle(e);
	console.log('CHK', id, Math.round(r.left), Math.round(r.width), Math.round(r.height), c.color, c.overflowX, c.unicodeBidi, c.marginLeft, c.marginRight);
}
</script>
HTML
run_js_check ua-width-align \
	"CHK h0 0 400 2 rgb(128, 128, 128) hidden isolate 0px 0px|CHK h1 149 102 2 rgb(128, 128, 128) hidden isolate 149px 149px|CHK h2 199 2 2 rgb(128, 128, 128) hidden isolate 199px 199px|CHK h3 0 102 2 rgb(128, 128, 128) hidden isolate 0px 298px|CHK h4 298 102 2 rgb(128, 128, 128) hidden isolate 298px 0px|CHK h5 149 102 2 rgb(128, 128, 128) hidden isolate 149px 149px|CHK h6 0 102 2 rgb(128, 128, 128) hidden isolate 0px 0px"

# 2. size, noshade, color (including size=1/0/-3/abc/2.9, color="", color=nosuch).
cat > "$work/size-color-noshade.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}#w{width:400px}</style><div id=w>
<hr id=s1 size=1>
<hr id=s0 size=0>
<hr id=sn size=-3>
<hr id=sa size=abc>
<hr id=sf size=2.9>
<hr id=s10 size=10>
<hr id=ns noshade size=5>
<hr id=cr color=red size=6>
<hr id=ce color="">
<hr id=cn color=nosuch>
</div><script>
for (const id of ['s1','s0','sn','sa','sf','s10','ns','cr','ce','cn']) {
	const e = document.getElementById(id), r = e.getBoundingClientRect(), c = getComputedStyle(e);
	console.log('CHK', id, Math.round(r.height), c.borderTopStyle, c.borderTopColor, c.borderBottomWidth, c.backgroundColor, c.height);
}
</script>
HTML
run_js_check size-color-noshade \
	"CHK s1 1 inset rgb(128, 128, 128) 0px rgba(0, 0, 0, 0) 0px|CHK s0 1 inset rgb(128, 128, 128) 0px rgba(0, 0, 0, 0) 0px|CHK sn 1 inset rgb(128, 128, 128) 0px rgba(0, 0, 0, 0) 0px|CHK sa 1 inset rgb(128, 128, 128) 0px rgba(0, 0, 0, 0) 0px|CHK sf 2 inset rgb(128, 128, 128) 1px rgba(0, 0, 0, 0) 0px|CHK s10 10 inset rgb(128, 128, 128) 1px rgba(0, 0, 0, 0) 8px|CHK ns 5 solid rgb(128, 128, 128) 1px rgb(128, 128, 128) 3px|CHK cr 6 solid rgb(255, 0, 0) 1px rgb(255, 0, 0) 4px|CHK ce 2 solid rgb(128, 128, 128) 1px rgba(0, 0, 0, 0) 0px|CHK cn 2 solid rgb(0, 0, 192) 1px rgb(0, 0, 192) 0px"

# 3. <hr> inside flex containers (auto inline margins shrink width unless margin:0).
cat > "$work/hr-flex.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}#c{display:flex;flex-direction:column;width:400px}</style>
<div id=c><hr id=h4><hr id=h5 width=100><hr id=h6 style="margin:0"></div>
<script>
for (const id of ['h4','h5','h6']) {
	const e = document.getElementById(id), r = e.getBoundingClientRect(), s = getComputedStyle(e);
	console.log('CHK', id, Math.round(r.left), Math.round(r.width), Math.round(r.height), s.marginLeft, s.marginRight);
}
</script>
HTML
run_js_check hr-flex \
	"CHK h4 199 2 2 199px 199px|CHK h5 149 102 2 149px 149px|CHK h6 0 400 2 0px 0px"

# 4. Post-render single dynamic mutation: toggling noshade (tests cascade_share_hint_named).
cat > "$work/dyn-noshade.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}#w{width:400px}</style><div id=w><hr id=a><hr id=b></div><script>
console.log('CHK before', getComputedStyle(a).borderTopStyle, getComputedStyle(b).borderTopStyle, getComputedStyle(b).backgroundColor);
requestAnimationFrame(() => setTimeout(() => {
	b.noShade = true;
	console.log('CHK after', getComputedStyle(a).borderTopStyle, getComputedStyle(b).borderTopStyle, getComputedStyle(b).backgroundColor);
}, 50));
</script>
HTML
run_js_check dyn-noshade \
	"CHK before inset inset rgba(0, 0, 0, 0)|CHK after inset solid rgb(128, 128, 128)"

# 5. Post-render single dynamic mutation: setting size=7 on one of two identical <hr> elements.
cat > "$work/dyn-size.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}#w{width:400px}</style><div id=w><hr id=a><hr id=b></div><script>
console.log('CHK before', Math.round(a.getBoundingClientRect().height), Math.round(b.getBoundingClientRect().height));
requestAnimationFrame(() => setTimeout(() => {
	b.size = '7';
	console.log('CHK after', Math.round(a.getBoundingClientRect().height), Math.round(b.getBoundingClientRect().height));
}, 50));
</script>
HTML
run_js_check dyn-size \
	"CHK before 2 2|CHK after 2 7"

# 6. The line's two shades: from a light gray while the border's color is left to currentcolor, else from its own color.
cat > "$work/shades.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0}body>*{margin:0 0 4px 0;box-sizing:border-box;height:12px}</style>
<hr style="border-width:5px"><hr style="border-width:5px;border-color:red"><div style="border:5px outset;color:red"></div><div style="border:5px solid;color:red"></div><div style="display:table;width:100%;border:5px inset;color:red"></div>
HTML
if timeout 60 "$browser" --render --output="$work/shades.ppm" --width=200 --height=80 "$work/shades.html" > "$work/shades.out" 2>&1; then
	got=$(/usr/bin/python3 -I - "$work/shades.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
pixels = data[-200 * 80 * 3:]
shades = []
for row in range(5):
    for depth in (2, 9):
        at = ((row * 16 + depth) * 200 + 100) * 3
        shades.append(pixels[at:at + 3].hex())
print(' '.join(shades))
PY
)
else
	got="no render"
fi
want="9a9a9a eeeeee ab0000 ff0000 eeeeee 9a9a9a ff0000 ff0000 ab0000 ff0000"
if [ "$got" = "$want" ]; then
	echo "PASS shades"
else
	echo "FAIL shades"
	echo "  want: $want"
	echo "  got:  $got"
	failed=1
fi

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
