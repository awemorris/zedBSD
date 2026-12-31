#!/bin/sh
# Checks min(), max() and clamp() with percentages that only a layout or a
# painting can measure: the used values of the boxes and of the drawing, and
# the computed values kept as written.
# Last line: browser-css-calc-layout-basis-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-css-calc-layout-basis-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-css-calc-layout-basis.XXXXXX")}
name=browser-css-calc-layout-basis-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

cat > "$work/values.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; font: 16px/20px monospace; }
.cb { width: 400px; height: 200px; position: relative; }
.m { position: absolute; top: 0; left: 0; }
</style>
<div class="cb">
<div id="w" style="width:min(10%, 100px)">a</div>
<div id="w2" style="width:min(100% - 2rem, 600px)">a</div>
<div id="h" style="height:min(50%, 500px)">a</div>
<div id="ml" style="margin-left:min(10%, 100px)">a</div>
<div id="ti" style="text-indent:min(10%, 100px)"><span id="tis">a</span></div>
<div style="display:grid;grid-template-columns:min(10%, 100px) 1fr"><div id="gc">a</div><div>b</div></div>
<div style="display:grid;grid-template-columns:minmax(min(10%, 100px), 50px) 1fr"><div id="gm">a</div><div>b</div></div>
</div>
<div style="width:400px"><div id="ha" style="height:min(50%, 500px)">a</div></div>
<div id="ls" style="font-size:20px; letter-spacing:min(10%, 100px)"><span id="lsc" style="font-size:40px">abcd</span></div>
<div id="ws" style="font-size:20px; word-spacing:min(10%, 100px)"><span id="wsc" style="font-size:40px">a b</span></div>
<span id="plain40" style="font-size:40px">abcd</span> <span id="plain40b" style="font-size:40px">a b</span>
<div id="s" style="text-indent:min(10%, 100px); background-position:min(10%, 100px) 0; background-size:min(10%, 100px) auto;
translate:min(10%, 100px); flex-basis:min(10%, 100px); gap:min(10%, 100px); border-radius:min(10%, 100px);
shape-margin:min(10%, 100px); letter-spacing:min(10%, 100px); word-spacing:min(10%, 100px); text-decoration-thickness:min(10%, 100px);
clip-path:inset(0 0 0 min(10%, 100px)); grid-template-columns:min(10%, 100px); border-image-width:min(10%, 100px); mask-size:min(10%, 100px)">s</div>
<script>
var failed = 0;
function check(label, got, want) {
	if (String(got) === String(want))
		console.log('PASS ' + label);
	else {
		console.log('FAIL ' + label + ': ' + got + ' want ' + want);
		failed = 1;
	}
}
check('width', w.offsetWidth, 40);
check('width-sum', w2.offsetWidth, 368);
check('height', h.offsetHeight, 100);
check('height-auto-cb', ha.offsetHeight, 20);
check('margin', ml.offsetLeft, 40);
check('text-indent', tis.offsetLeft, 40);
check('grid-column', gc.offsetWidth, 40);
check('grid-minimum', gm.offsetWidth, 50);
check('letter-spacing-inherited', lsc.offsetWidth - plain40.offsetWidth, 16);
check('word-spacing-inherited', wsc.offsetWidth - plain40b.offsetWidth, 4);
var style = getComputedStyle(s);
var names = ['text-indent', 'translate', 'flex-basis', 'row-gap', 'border-top-left-radius', 'shape-margin', 'letter-spacing', 'word-spacing', 'text-decoration-thickness', 'grid-template-columns', 'background-position-x', 'border-image-width'];
for (var name of names) {
	var value = style.getPropertyValue(name);
	check('computed-' + name, value, 'min(10%, 100px)');
}
check('computed-background-size', style.backgroundSize, 'min(10%, 100px) auto');
check('computed-mask-size', style.maskSize, 'min(10%, 100px) auto');
check('computed-clip-path', style.clipPath, 'inset(0px 0px 0px min(10%, 100px))');
console.log('VALUES ' + (failed ? 'bad' : 'ok'));
</script>
HTML

cat > "$work/paint.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body { margin: 0; background: #fff; }
div { position: absolute; left: 0; width: 400px; height: 200px; }
#bg { top: 0; background: linear-gradient(#f00, #f00) no-repeat; background-size: min(10%, 100px) 100%; }
#br { top: 200px; background: #f00; border-radius: min(10%, 100px); }
#cp { top: 400px; background: #f00; clip-path: inset(0 0 0 min(10%, 100px)); }
#bi { top: 600px; box-sizing: border-box; border: 1px solid; border-image: linear-gradient(#f00, #f00) 1; border-image-width: min(10%, 100px); }
</style>
<div id="bg"></div><div id="br"></div><div id="cp"></div><div id="bi"></div>
HTML

failed=0
timeout 120 "$browser" --run --settle-ms=500 "$work/values.html" > "$work/out" 2>&1
grep -E '^(FAIL|VALUES)' "$work/out"
grep -q '^VALUES ok$' "$work/out" || failed=1

timeout 120 "$browser" --render --width=600 --height=800 --output="$work/paint.ppm" "$work/paint.html" > "$work/out-paint" 2>&1
/usr/bin/python3 - "$work/paint.ppm" <<'PY' || failed=1
import sys
data = open(sys.argv[1], 'rb').read()
head = data.split(b'\n', 3)
width = int(head[1].split()[0])
pixels = head[3]
def red(x, y):
	at = (y * width + x) * 3
	return pixels[at] > 200 and pixels[at + 1] < 60
bad = 0
for label, x, y, want in [
	('background-size', 20, 100, True), ('background-size-past', 50, 100, False),
	('border-radius', 10, 219, True), ('border-radius-corner', 2, 201, False),
	('clip-path-cut', 20, 500, False), ('clip-path', 50, 500, True),
	('border-image', 20, 700, True), ('border-image-past', 50, 700, False)]:
	if red(x, y) != want:
		print('FAIL paint ' + label + ': red=' + str(red(x, y)))
		bad = 1
sys.exit(bad)
PY

if [ "$failed" -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
