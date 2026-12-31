#!/bin/sh
# Checks that a mask whose place or size a script changes after the page was
# drawn shows as one that had them from the start: one layer, layers in a
# list, an inline box, and a ::before that takes them from its element.
# Last line: browser-mask-place-change-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mask-place-change-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-mask-place-change-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-mask-place-change.XXXXXX")}
mkdir -p "$work" || exit 1
status=0

# Seven rows of 40 pixels: on the left the box as it was changed, on the right one made so; the last row is not changed.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>
body{margin:0;background:#fff;font:20px/40px monospace}
.row{position:absolute;width:100px;height:40px}
.m,.p::before{background:#00f;mask-image:linear-gradient(90deg,#000 50%,transparent 50%);mask-size:40px 40px;mask-repeat:repeat-x}
.b{width:100px;height:40px}
.p::before{content:"";display:block;width:100px;height:40px;mask-position:inherit}
</style><body><script>
const rows = [
	['m b', '', e => { e.maskPosition = '10px 0'; }],
	['m b', '', e => { e.maskSize = '20px 20px'; }],
	['m b', '', e => { e.maskSize = 'contain'; e.maskPosition = '25% 0'; }],
	['m b', 'mask-image:linear-gradient(90deg,#000 50%,transparent 50%),linear-gradient(#000,#000);mask-composite:intersect;mask-size:40px 40px,30px 30px', e => { e.maskPosition = '5px 0, 0 5px'; }],
	['m', 'inline', e => { e.maskPosition = '15px 0'; }],
	['p', '', e => { e.maskPosition = '10px 0'; }],
	['m b', '', () => {}]];
const change = [];
rows.forEach(([type, css, set], n) => [0, 1].forEach(side => {
	const row = document.createElement('div'), box = document.createElement(css === 'inline' ? 'span' : 'div');
	row.className = 'row';
	row.style.cssText = 'left:' + side * 100 + 'px;top:' + n * 40 + 'px';
	box.className = type;
	if (css === 'inline')
		box.textContent = 'words';
	else
		box.style.cssText = css;
	row.append(box);
	document.body.append(row);
	if (side)
		set(box.style);
	else
		change.push(() => set(box.style));
}));
// One change in each frame, those the page is laid out again for first: the rest are painted into the boxes that stand.
const order = [6, 5, 4, 3, 2, 1, 0];
const step = () => {
	if (order.length === 0)
		return;
	change[order.shift()]();
	requestAnimationFrame(() => setTimeout(step, 30));
};
onload = () => setTimeout(step, 100);
</script>
HTML

# The left and the right half of each row are the same picture, and no row but the last is the unchanged one.
timeout 60 "$browser" --render --threads --settle-ms=1500 --width=200 --height=280 --output="$work/page.ppm" "$work/page.html" 2> "$work/log" || status=1
/usr/bin/python3 -I - "$work/page.ppm" <<'PY' || status=1
import sys
data = open(sys.argv[1], 'rb').read()
_, size, _, pixels = data.split(b'\n', 3)
width = int(size.split()[0])
def half(row, side):
    return b''.join(pixels[((row * 40 + y) * width + side * 100) * 3:][:300] for y in range(40))
bad = 0
for row in range(7):
    if half(row, 0) != half(row, 1):
        print('row %d: the changed mask is not the made one' % row)
        bad = 1
    if row < 6 and half(row, 0) == half(6, 0):
        print('row %d: the mask did not change' % row)
        bad = 1
sys.exit(bad)
PY
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
