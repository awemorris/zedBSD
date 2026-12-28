#!/bin/sh
# Checks that min(), max() and clamp() with a percentage are measured by the layout in the
# translate functions of transform, and in background-position, mask-position and object-position,
# whose percentages are of the room the picture leaves (CSS Values 4 section 10).
# Last line: browser-position-minmax-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-position-minmax-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-position-minmax-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/$name.XXXXXX")}
mkdir -p "$work" || exit 1

# The computed values, and halfway of a transition whose function lists do not match.
cat > "$work/values.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; }
#b { position: absolute; left: 0; top: 0; width: 100px; height: 100px; }
</style>
<div id=b></div>
<script>
var b = document.getElementById('b'), c = getComputedStyle(b);
['max(10%, 60px)', 'min(10%, 60px)', 'clamp(20px, 10%, 60px)'].forEach(function (value) {
	var out = [];
	b.style.cssText = 'transform: translate(' + value + ', ' + value + ') scale(2)';
	out.push(c.transform);
	b.style.cssText = 'background-position: ' + value + ' 0px';
	out.push(c.backgroundPosition);
	b.style.cssText = 'object-position: ' + value + ' 0px';
	out.push(c.objectPosition);
	b.style.cssText = 'mask-position: ' + value + ' 0px';
	out.push(c.maskPosition);
	console.log('ROW ' + out.join('|'));
});
b.style.cssText = 'transform: translateX(0px)';
c.transform;
b.style.transition = 'transform 1s linear -0.5s';
c.transform;
b.style.transform = 'translateX(max(10%, 60px))';
c.transform;
b.getAnimations().forEach(function (a) { a.pause(); a.currentTime = 0; });
console.log('ROW half ' + b.getBoundingClientRect().x);
</script>
HTML

# Rows 20 pixels high of a red picture 20 pixels wide in a room of 80 (the box is 100): where its left edge is.
cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset=utf-8>
<style>
body { margin: 0; background: white; }
div, img { display: block; width: 100px; height: 20px; }
.g { background: linear-gradient(red, red) no-repeat; background-size: 20px 20px; }
.t { background: linear-gradient(red, red) no-repeat, linear-gradient(blue, blue) no-repeat; background-size: 20px 20px; }
.m { background: red; mask: linear-gradient(black, black) no-repeat; mask-size: 20px 20px; }
</style>
<div class=g style="background-position: max(50%, 10px) 0"></div>
<div class=g style="background-position: min(50%, 10px) 0"></div>
<div class=t style="background-position: max(50%, 10px) 0, min(50%, 10px) 0"></div>
<div class=m style="mask-position: max(50%, 10px) 0"></div>
<img style="object-fit: none; object-position: max(50%, 10px) 0" src="data:image/svg+xml,<svg xmlns='http://www.w3.org/2000/svg' width='20' height='20'><rect width='20' height='20' fill='red'/></svg>">
HTML

timeout 30 "$browser" --run --settle-ms=300 --width=700 --height=600 "$work/values.html" > "$work/values.out" 2>&1 || {
	echo "$name: FAIL (run)"
	exit 1
}
timeout 30 "$browser" --render --settle-ms=300 --width=700 --height=100 --output="$work/page.ppm" "$work/page.html" > "$work/page.out" 2>&1 || {
	echo "$name: FAIL (render)"
	exit 1
}

/usr/bin/python3 -I - "$work/values.out" "$work/page.ppm" <<'PY' || { echo "$name: FAIL"; exit 1; }
import sys

got = [line[line.index('ROW '):].strip() for line in open(sys.argv[1], errors='replace') if 'ROW ' in line]
want = [
    'ROW matrix(2, 0, 0, 2, 60, 60)|max(10%, 60px) 0px|max(10%, 60px) 0px|max(10%, 60px) 0px',
    'ROW matrix(2, 0, 0, 2, 10, 10)|min(10%, 60px) 0px|min(10%, 60px) 0px|min(10%, 60px) 0px',
    'ROW matrix(2, 0, 0, 2, 20, 20)|clamp(20px, 10%, 60px) 0px|clamp(20px, 10%, 60px) 0px|clamp(20px, 10%, 60px) 0px',
    'ROW half 30',
]
failed = 0
if got != want:
    print('values:', *got, sep='\n  ')
    failed = 1

data = open(sys.argv[2], 'rb').read()
head = data.split(b'\n', 3)
width, height = map(int, head[1].split())
pixels = head[3]


def row(y):
    line = pixels[y * width * 3:(y + 1) * width * 3]
    out = []
    for x in range(100):
        colour = tuple(line[x * 3:x * 3 + 3])
        if colour != (255, 255, 255) and (not out or out[-1][0] != colour or out[-1][2] != x - 1):
            out.append([colour, x, x])
        elif colour != (255, 255, 255):
            out[-1][2] = x
    return [tuple(run) for run in out]


red = (255, 0, 0)
blue = (0, 0, 255)
rows = [
    [(red, 40, 59)],
    [(red, 10, 29)],
    [(blue, 10, 29), (red, 40, 59)],
    [(red, 40, 59)],
    [(red, 40, 59)],
]
for index, expected in enumerate(rows):
    seen = row(index * 20 + 10)
    if seen != expected:
        print('row %d: %r, not %r' % (index, seen, expected))
        failed = 1
sys.exit(failed)
PY
echo "$name: PASS"
