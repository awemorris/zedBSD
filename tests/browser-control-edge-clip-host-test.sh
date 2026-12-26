#!/bin/sh
# Checks that low <input>, single-line <select>, and list-box <select> expand
# vertical glyph clipping to the padding box while keeping horizontal clipping
# at the content box and clipping rounded-corner controls inside their border
# radius (CSS Overflow Module Level 3 section 3.1).
# Last line: browser-control-edge-clip-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-edge-clip-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-control-edge-clip-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-control-edge-clip.XXXXXX")} || exit 1

cat > "$work/test.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><title>control edge clip</title>
<style>
@font-face { font-family: D; src: url(/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf); }
body { margin: 0; background: #fff; font-family: D; }
input, select {
	position: absolute;
	left: 10px;
	font-family: D;
	font-size: 32px;
	background: #eef;
	color: #000;
	border: 2px solid #00f;
	box-sizing: border-box;
	appearance: none;
}
/* Low input: height 40, border 2, padding 12 top/bottom -> content y=[14..26], padding y=[2..38] */
#in1 { top: 10px; width: 260px; height: 40px; padding: 12px 10px; }
/* Single-line select: same geometry */
#sel1 { top: 60px; width: 260px; height: 40px; padding: 12px 10px; }
/* List-box select: height 110, border 2, padding 12 top/bottom -> content y=[14..96], padding y=[2..108] */
#selbox { top: 110px; width: 260px; height: 110px; padding: 12px 10px; }
/* Horizontally scrolled input with 28px horizontal padding: padding x=[2..30] must stay clean */
#hscroll { top: 230px; width: 220px; height: 48px; padding: 6px 28px; }
/* Rounded corner input with large border-radius and small horizontal padding */
#rounded { top: 290px; width: 220px; height: 48px; padding: 10px 4px; border-radius: 24px; border: 2px solid #00f; }
</style>
<body>
<input id="in1" value="gjpqy ẤỂỖ">
<select id="sel1"><option>gjpqy ẤỂỖ</option></select>
<select id="selbox" size="3"><option>ẤỂỖ gjpqy</option><option>Row 2</option><option>gjpqy ẤỂỖ</option></select>
<input id="hscroll" value="MMMMMMMMMMMMMMMMMMMMMMMMMMMM">
<input id="rounded" value="WWWWWWWWWWWWWWWWWWWW">
<script>
var hs = document.getElementById('hscroll');
hs.focus();
hs.setSelectionRange(12, 12);
hs.scrollLeft = 40;
</script>
</body>
HTML

timeout 60 "$browser" --render --output="$work/out.ppm" --font=/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf --width=300 --height=360 --settle-ms=500 "$work/test.html" > "$work/render.log" 2>&1
if [ ! -s "$work/out.ppm" ]; then
	echo "$name: FAIL (no ppm)"
	exit 1
fi

/usr/bin/python3 - "$work/out.ppm" <<'PY'
import sys

with open(sys.argv[1], 'rb') as f:
	magic = f.readline().strip()
	assert magic == b'P6', magic
	line = f.readline()
	while line.startswith(b'#'):
		line = f.readline()
	w, h = map(int, line.split())
	maxv = int(f.readline().strip())
	data = f.read()

def px(x, y):
	i = (y * w + x) * 3
	return (data[i], data[i + 1], data[i + 2])

def has_dark(x0, y0, x1, y1):
	for y in range(y0, y1):
		for x in range(x0, x1):
			r, g, b = px(x, y)
			if r < 100 and g < 100 and b < 100:
				return True
	return False

failed = 0
def check(label, ok, detail=''):
	global failed
	if ok:
		print('PASS ' + label)
	else:
		print('FAIL ' + label + (': ' + detail if detail else ''))
		failed = 1

# 1. #in1 (top=10, height=40, border=2, padding=12): top padding y=[13..22], bottom padding y=[38..47]
check('input-top-padding-ink', has_dark(22, 13, 250, 22), 'no dark ink in input top padding')
check('input-bottom-padding-ink', has_dark(22, 38, 250, 47), 'no dark ink in input bottom padding')

# 2. #sel1 (top=60, height=40, border=2, padding=12): top padding y=[63..72], bottom padding y=[88..97]
check('select1-top-padding-ink', has_dark(22, 63, 250, 72), 'no dark ink in 1-line select top padding')
check('select1-bottom-padding-ink', has_dark(22, 88, 250, 97), 'no dark ink in 1-line select bottom padding')

# 3. #selbox (top=110, height=110, border=2, padding=12): bottom padding y=[208..217]
check('listbox-bottom-padding-ink', has_dark(22, 208, 240, 217), 'no dark ink in listbox bottom padding')

# 4. #hscroll (left=10, top=230, border=2, hpad=28): left padding x=[13..37] and right padding x=[203..227] must have NO dark ink
check('hscroll-left-padding-clean', not has_dark(13, 234, 37, 274), 'dark ink leaked into left horizontal padding')
check('hscroll-right-padding-clean', not has_dark(203, 234, 227, 274), 'dark ink leaked into right horizontal padding')

# 5. #rounded (left=10, top=290, width=220, height=48, border-radius=24):
# Outer corner triangles outside the 24px radius circle (e.g. (11,291)..(15,295) and (225,291)..(229,295)) must stay white (#fff), never dark ink!
check('rounded-top-left-outside-clean', not has_dark(10, 290, 16, 296), 'dark ink bled outside top-left rounded corner')
check('rounded-top-right-outside-clean', not has_dark(224, 290, 230, 296), 'dark ink bled outside top-right rounded corner')
check('rounded-bottom-left-outside-clean', not has_dark(10, 332, 16, 338), 'dark ink bled outside bottom-left rounded corner')
check('rounded-bottom-right-outside-clean', not has_dark(224, 332, 230, 338), 'dark ink bled outside bottom-right rounded corner')

print('DONE ' + ('PASS' if failed == 0 else 'FAIL'))
sys.exit(0 if failed == 0 else 1)
PY
status=$?
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
