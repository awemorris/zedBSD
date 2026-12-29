#!/bin/sh
# Checks fonts larger than 400px: advances and line heights follow the
# written size up to 10000px; glyphs larger than the rasterizer draws
# (1024px), written or scaled by a transform, are painted and do not make
# the page fail; pages of fonts up to 400px are painted as before.
# Last line: browser-large-font-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-large-font-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-large-font-host-test
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-large-font.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
failures=0

# Writes a page of a white body with the style rules $2 and the body $3.
page() {
	printf '<!DOCTYPE html><meta charset="utf-8"><title>large-font</title>\n<style>body{margin:0;background:#fff}%s</style>\n%s\n' "$2" "$3" > "$work/$1.html"
}

# Renders the page $1 into $1.ppm (or with --render-gpu into $1-gpu.ppm) with a viewport of $2 by $3.
render() {
	if ! timeout 120 "$browser" --render --settle-ms=1000 --width="$2" --height="$3" --output="$work/$1.ppm" "$work/$1.html" > "$work/$1.log" 2>&1; then
		echo "FAIL render $1: $(tail -1 "$work/$1.log")"
		failures=$((failures + 1))
	fi
}
render_gpu() {
	if ! timeout 120 "$browser" --render-gpu --settle-ms=1000 --width="$2" --height="$3" --output="$work/$1-gpu.ppm" "$work/$1.html" > "$work/$1-gpu.log" 2>&1; then
		echo "FAIL render-gpu $1: $(tail -1 "$work/$1-gpu.log")"
		failures=$((failures + 1))
	fi
}

# 1: the advance and the line height of one letter at large sizes are in proportion to the size.
page sizes 'div{white-space:nowrap;line-height:normal;font-family:sans-serif}' '<div id="d400" style="font-size:400px"><span id="s400">A</span></div>
<div id="d600" style="font-size:600px"><span id="s600">A</span></div>
<div id="d1000" style="font-size:1000px"><span id="s1000">A</span></div>
<div id="d1500" style="font-size:1500px"><span id="s1500">A</span></div>
<div id="d10000" style="font-size:10000px"><span id="s10000">A</span></div>
<script>
addEventListener("load", function () {
	var checks = 0, failed = 0;
	function check(label, got, want) {
		var good = Math.abs(got - want) <= want * 0.01;
		checks++;
		if (!good)
			failed++;
		console.log((good ? "PASS " : "FAIL ") + label + ": " + got + (good ? "" : ", expected " + want));
	}
	function width(size) { return document.getElementById("s" + size).getBoundingClientRect().width; }
	function height(size) { return document.getElementById("d" + size).getBoundingClientRect().height; }
	[600, 1000, 1500, 10000].forEach(function (size) {
		check("1 width " + size, width(size), width(400) * size / 400);
		check("1 line height " + size, height(size), height(400) * size / 400);
	});
	console.log("DONE " + checks + " " + failed);
});
</script>'
timeout 60 "$browser" --run --width=800 --height=600 "$work/sizes.html" > "$work/sizes.log" 2>&1
grep -E '^(console: )?(PASS|FAIL|DONE)' "$work/sizes.log"
if ! grep -q 'DONE 8 0' "$work/sizes.log"; then
	echo "FAIL 1 sizes"
	failures=$((failures + 1))
fi

# 2: a page of 300px.
page p300 'div{font:300px/1 sans-serif}' '<div>A</div>'
render p300 400 400

# 3: 1500px, five times the 300px page.
page p1500 'div{font:1500px/1 sans-serif}' '<div>A</div>'
render p1500 2000 2000
render_gpu p1500 2000 2000

# 4: a 400px font scaled by five, as a 2000px font.
page scaled 'div{font:400px/1 sans-serif;transform:scale(5);transform-origin:0 0}' '<div>A</div>'
page p2000 'div{font:2000px/1 sans-serif}' '<div>A</div>'
render scaled 2000 2000
render p2000 2000 2000
render_gpu scaled 2000 2000

# 5: a part of a large glyph seen through a small viewport.
page shifted 'div{font:1000px/1 sans-serif;white-space:nowrap;margin-left:-300px;margin-top:-300px}' '<div>A</div>'
page unshifted 'div{font:1000px/1 sans-serif;white-space:nowrap}' '<div>A</div>'
render shifted 800 800
render unshifted 3000 3000

# 6: small text above and a frame below the scaled glyph all show.
page around 'p{margin:0;font:20px/20px sans-serif;color:#f00}div{font:400px/1 sans-serif;transform:scale(5);transform-origin:0 0}iframe{display:block;border:0;margin-top:1700px;width:400px;height:200px}' '<p>small</p><div>A</div><iframe srcdoc="&lt;body style=&quot;margin:0;background:#0a0&quot;&gt;"></iframe>'
render around 2000 2500

# 6: large text before a frame that holds large text of its own.
page frames 'div{font:1500px/1 sans-serif}iframe{display:block;border:0;width:1600px;height:1500px}' '<div>A</div><iframe srcdoc="&lt;body style=&quot;margin:0&quot;&gt;&lt;div style=&quot;font:1500px/1 sans-serif;color:#00f&quot;&gt;A"></iframe>'
render frames 2000 3000

# 7: a colour set by script after the load is painted as from the start.
page changed 'div{font:1500px/1 sans-serif}' '<div id="d">A</div>
<script>
addEventListener("load", function () {
	setTimeout(function () { document.getElementById("d").style.color = "#00f"; }, 50);
});
</script>'
page blue 'div{font:1500px/1 sans-serif;color:#00f}' '<div id="d">A</div>'
render changed 2000 2000
render blue 2000 2000

# 8: shadow, stroke and underline of large text.
page decorated 'div{font:1500px/1 sans-serif;color:#000;text-shadow:20px 20px 0 #f00;-webkit-text-stroke:4px #00f;text-decoration:underline}' '<div>A</div>'
render decorated 2000 2000

if ! /usr/bin/python3 -I - "$work" <<'PY'
import os
import sys

work = sys.argv[1]
bad = []

def load(name):
    try:
        data = open(os.path.join(work, name + '.ppm'), 'rb').read()
    except OSError:
        return None
    head = data.split(b'\n', 3)
    w, h = map(int, head[1].split())
    return (w, h, head[3])

def box(picture, keep):
    """The bounds (left, top, right, bottom) of the pixels keep accepts, and their count."""
    w, h, px = picture
    left, top, right, bottom, count = w, h, -1, -1, 0
    for y in range(h):
        row = px[y * w * 3:(y + 1) * w * 3]
        if row.count(255) == len(row):
            continue
        for x in range(w):
            if keep(row[x * 3], row[x * 3 + 1], row[x * 3 + 2]):
                count += 1
                left = min(left, x)
                right = max(right, x)
                top = min(top, y)
                bottom = y
    return (left, top, right, bottom), count

def dark(r, g, b):
    return r < 128 and g < 128 and b < 128

def red(r, g, b):
    return r > 200 and g < 60 and b < 60

def green(r, g, b):
    return r < 60 and g > 120 and b < 60

def blue(r, g, b):
    return b > 200 and r < 60 and g < 60

def black(r, g, b):
    return r < 60 and g < 60 and b < 60

def ink(label, name, keep, least=100):
    picture = load(name)
    if picture is None:
        bad.append(label + ': no picture')
        return
    count = box(picture, keep)[1]
    if count < least:
        bad.append('%s: %d pixels' % (label, count))

def near(label, name, want, limit, keep=dark):
    picture = load(name)
    if picture is None:
        bad.append(label + ': no picture')
        return None
    got = box(picture, keep)[0]
    if any(abs(a - b) > limit for a, b in zip(got, want)):
        bad.append('%s: box %s, expected %s' % (label, got, want))
    return got

# 2: the box of the 300px letter, as measured before fonts over 400px were laid out.
small = near('2 300px', 'p300', (12, 42, 163, 239), 0)
if small is not None:
    five = tuple(v * 5 for v in small)
    near('3 1500px', 'p1500', five, 8)
    near('3 1500px gpu', 'p1500-gpu', five, 8)

# 3: the GPU's box is the CPU's.
cpu = load('p1500')
if cpu is not None:
    near('3 1500px gpu against cpu', 'p1500-gpu', box(cpu, dark)[0], 2)

# 4: the scaled 400px letter is where the 2000px one is.
large = load('p2000')
if large is None:
    bad.append('4 2000px: no picture')
else:
    ink('4 2000px', 'p2000', dark, 100000)
    want = box(large, dark)[0]
    near('4 scaled', 'scaled', want, 8)
    near('4 scaled gpu', 'scaled-gpu', want, 8)
    scaled = load('scaled')
    if scaled is not None:
        near('4 scaled gpu against cpu', 'scaled-gpu', box(scaled, dark)[0], 2)

# 5: the viewport shows the part of the glyph the large picture has there.
part = load('shifted')
whole = load('unshifted')
if part is None or whole is None:
    bad.append('5 shifted: no picture')
else:
    differ = 0
    for y in range(800):
        a = part[2][y * part[0] * 3:(y * part[0] + 800) * 3]
        start = ((y + 300) * whole[0] + 300) * 3
        b = whole[2][start:start + 800 * 3]
        if a != b:
            differ += sum(1 for u, v in zip(a, b) if abs(u - v) > 8)
    if differ != 0:
        bad.append('5 shifted: %d channels differ' % differ)
    ink('5 shifted ink', 'shifted', dark, 1000)

# 6: the small text, the large letter and the frame are all there.
ink('6 small text', 'around', red, 20)
ink('6 large letter', 'around', black, 100000)
ink('6 frame', 'around', green, 10000)
ink('6 letter before the frame', 'frames', black, 100000)
ink('6 letter in the frame', 'frames', blue, 100000)

# 7: the colour set by script is painted as the one from the start.
ink('7 blue', 'blue', blue, 100000)
a = load('changed')
b = load('blue')
if a is None or b is None or a != b:
    bad.append('7 changed: differs from the page of that colour')

# 8: shadow, stroke, fill and underline.
ink('8 shadow', 'decorated', red, 1000)
ink('8 stroke', 'decorated', blue, 1000)
ink('8 fill', 'decorated', black, 100000)

for line in bad:
    print('FAIL ' + line)
sys.exit(1 if bad else 0)
PY
then
	failures=$((failures + 1))
fi

if [ "$failures" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL ($failures; work in $work)"
fi
[ "$failures" -eq 0 ]
