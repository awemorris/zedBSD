#!/bin/sh
# Checks that boxes painted with the same gradient show the same picture, and
# that boxes whose gradient differs in one stop, in its angle or in the size
# it is drawn at show their own: more gradients than a painting keeps, in
# rows that repeat them, by the CPU and by the GPU.
# Last line: browser-gradient-repeat-boxes-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-gradient-repeat-boxes-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-gradient-repeat-boxes-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-gradient-repeat-boxes.XXXXXX")}
mkdir -p "$work" || exit 1
status=0

# Twelve columns of 20 pixels: ten of other stops, one of another angle, one of another size.  Four rows; the third is in the opposite order.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}div{position:absolute;width:20px;height:20px}</style><body><script>
for (let row = 0; row < 4; row++) {
	for (let n = 0; n < 12; n++) {
		const column = row === 2 ? 11 - n : n, box = document.createElement('div'), red = column * 20;
		box.style.left = column * 20 + 'px';
		box.style.top = row * 20 + 'px';
		box.style.background = 'linear-gradient(' + (column === 10 ? 135 : 45) + 'deg, rgb(' + (column < 10 ? red : 0) + ',0,0), #00f)' + (column === 11 ? ' 0 0/10px 10px' : '');
		document.body.append(box);
	}
}
</script>
HTML

# Every row is the first one; every column is its own picture, and begins with its own red.
check() {
	/usr/bin/python3 -I - "$1" "$2" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
_, size, _, pixels = data.split(b'\n', 3)
width = int(size.split()[0])
def box(column, row):
    return b''.join(pixels[((row * 20 + y) * width + column * 20) * 3:][:60] for y in range(20))
bad = 0
first = [box(column, 0) for column in range(12)]
for row in range(1, 4):
    for column in range(12):
        if box(column, row) != first[column]:
            print('%s: row %d column %d is another picture' % (sys.argv[2], row, column))
            bad = 1
if len(set(first)) != 12:
    print('%s: %d pictures, not 12' % (sys.argv[2], len(set(first))))
    bad = 1
for column in range(10):
    red = first[column][19 * 60]
    if abs(red - column * 20) > 12:
        print('%s: column %d begins with red %d' % (sys.argv[2], column, red))
        bad = 1
sys.exit(bad)
PY
}
for mode in render render-gpu; do
	if ! timeout 60 "$browser" --$mode --settle-ms=300 --width=240 --height=80 --output="$work/$mode.ppm" "$work/page.html" 2> "$work/$mode.log"; then
		echo "$mode: did not draw"
		status=1
		continue
	fi
	check "$work/$mode.ppm" "$mode" || status=1
done
if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
