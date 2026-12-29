#!/bin/sh
# Checks on the Linux host that large gradients, which the browser paints from a
# color ramp and draws only where they are seen, have the colors their
# definitions give (https://drafts.csswg.org/css-images-4/), by the CPU and by
# the GPU: linear ones at an angle and to a corner, radial circles and ellipses
# (one centered off its box), conic ones, the three repeating, hard-edged
# stripes, see-through colors and stops all at one place.  Also that a paint
# makes no more than a ramp's pixels of a gradient over a box of 400 by 200000
# pixels, and that two scenes that differ only in a gradient's ramp geometry
# (a conic one's from angle, its center) are told apart, so that the view draws
# them again (tests/browser-gradient-ramp-host-test.c), and that a ramp is drawn
# right when the textures of the frame's pictures leave no room for one of its
# own (sixteen pictures of 1024 by 1024 pixels under the gradient's box).
# Last line: browser-gradient-ramp-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-gradient-ramp-host-test.sh [WORK_DIR]
# The browser's build directory (its obj/ and lib/) is the one above BROWSER's.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-gradient-ramp.XXXXXX")}
name=browser-gradient-ramp-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
build=$(cd "$(dirname -- "$browser")/.." && pwd)
CC=${CC:-cc}
status=0

# The pages: scrollers of 100 by 100 in a grid of four, each over a box of 400 by 20000 pixels.
/usr/bin/python3 -I - "$work" <<'PY' || { echo "$name: FAIL (pages)"; exit 1; }
import math, struct, sys, zlib

work = sys.argv[1]
W, H = 400, 20000

# Each case: its name, its CSS, the scroll of its box, whether it has hard edges (compared only away from them), and
# its definition: (kind, geometry, repeating, stops).  A stop is (place, (r, g, b, a)), its place a fraction of the
# gradient's length (of a turn for a conic one).
RED, GREEN, BLUE, YELLOW, CYAN, MAGENTA = (255, 0, 0, 1), (0, 255, 0, 1), (0, 0, 255, 1), (255, 255, 0, 1), (0, 255, 255, 1), (255, 0, 255, 1)
BLACK, WHITE = (0, 0, 0, 1), (255, 255, 255, 1)

def line_of(direction):
    return abs(W * direction[0]) + abs(H * direction[1])

def angle(degrees):
    return (math.sin(math.radians(degrees)), -math.cos(math.radians(degrees)))

# "to bottom right": the line through the middle at which the two other corners have the 50% color.
def corner_bottom_right():
    norm = math.hypot(W, H)
    return (H / norm, W / norm)

def px(line, stops):
    return [(at / line, color) for at, color in stops]

cases = []
def linear(name, css, scroll, direction, stops, repeating=False, sharp=False):
    cases.append((name, css, scroll, sharp, ('linear', direction, repeating, stops)))
def radial(name, css, scroll, center, radii, stops, repeating=False, sharp=False):
    cases.append((name, css, scroll, sharp, ('radial', (center, radii), repeating, stops)))
def conic(name, css, scroll, center, start, stops, repeating=False, sharp=False):
    cases.append((name, css, scroll, sharp, ('conic', (center, start), repeating, stops)))

linear('angle', 'linear-gradient(170deg, #f00, #00f)', (150, 9950), angle(170), [(0, RED), (1, BLUE)])
linear('corner', 'linear-gradient(to bottom right, #ff0, #0ff 50%, #f0f)', (150, 9950), corner_bottom_right(),
       [(0, YELLOW), (0.5, CYAN), (1, MAGENTA)])
radial('circle', 'radial-gradient(circle 8000px at 200px 5000px, #f00, #00f)', (150, 9950), (200, 5000), (8000, 8000),
       [(0, RED), (1, BLUE)])
radial('ellipse', 'radial-gradient(3000px 9000px at 100px 10000px, #0f0, #000 50%, #00f)', (100, 13000), (100, 10000),
       (3000, 9000), [(0, GREEN), (0.5, BLACK), (1, BLUE)])
radial('outside', 'radial-gradient(circle 15000px at -2000px 30000px, #fff, #f00)', (150, 19800), (-2000, 30000),
       (15000, 15000), [(0, WHITE), (1, RED)])
conic('conic', 'conic-gradient(from 30deg at 200px 10000px, #f00, #0f0 33%, #00f 66%, #f00)', (150, 9950),
      (200, 10000), 30, [(0, RED), (0.33, GREEN), (0.66, BLUE), (1, RED)])
period = line_of(angle(170))
linear('repeat-linear', 'repeating-linear-gradient(170deg, #f00 0px, #00f 40px, #f00 80px)', (150, 9950), angle(170),
       px(period, [(0, RED), (40, BLUE), (80, RED)]), repeating=True)
radial('repeat-radial', 'repeating-radial-gradient(circle 1000px at 200px 5000px, #000 0px, #fff 50px, #000 100px)',
       (150, 5300), (200, 5000), (1000, 1000), [(0, BLACK), (0.05, WHITE), (0.1, BLACK)], repeating=True)
conic('repeat-conic', 'repeating-conic-gradient(from 0deg at 200px 10000px, #f00 0deg, #00f 10deg, #f00 20deg)',
      (150, 9800), (200, 10000), 0, [(0, RED), (10 / 360, BLUE), (20 / 360, RED)], repeating=True)
period = line_of(angle(45))
linear('stripes', 'repeating-linear-gradient(45deg, #f00 0 20px, #00f 20px 40px)', (150, 9950), angle(45),
       px(period, [(0, RED), (20, RED), (20, BLUE), (40, BLUE)]), repeating=True, sharp=True)
linear('alpha', 'linear-gradient(135deg, rgba(255, 0, 0, 0.5), rgba(0, 0, 255, 0))', (150, 9950), angle(135),
       [(0, (255, 0, 0, 0.5)), (1, (0, 0, 255, 0))])
# Stops all at one place are a step there, the first color before and the last after, repeating or not (as the
# browser draws them).
linear('one-place', 'linear-gradient(170deg, #f00 50%, #00f 50%)', (150, 9950), angle(170),
       [(0.5, RED), (0.5, BLUE)], sharp=True)
linear('one-place-repeat', 'repeating-linear-gradient(170deg, #f00 50%, #00f 50%)', (150, 9950), angle(170),
       [(0.5, RED), (0.5, BLUE)], sharp=True)

def mix(stops, t, repeating):
    first, last = stops[0][0], stops[-1][0]
    if repeating and last > first:
        t = first + ((t - first) / (last - first) % 1.0) * (last - first)
    if t <= first:
        color = stops[0][1]
    elif t >= last:
        color = stops[-1][1]
    else:
        for (a, low), (b, high) in zip(stops, stops[1:]):
            if t < b:
                share = (t - a) / (b - a)
                alpha = low[3] + (high[3] - low[3]) * share
                premultiplied = [low[c] * low[3] + (high[c] * high[3] - low[c] * low[3]) * share for c in range(3)]
                color = tuple(v / alpha if alpha else 0 for v in premultiplied) + (alpha,)
                break
    # Laid over the white page.
    return tuple(color[c] * color[3] + 255 * (1 - color[3]) for c in range(3))

def expect(definition, x, y):
    kind, geometry, repeating, stops = definition
    if kind == 'linear':
        dx, dy = geometry
        t = ((x - W / 2) * dx + (y - H / 2) * dy) / line_of(geometry) + 0.5
    elif kind == 'radial':
        (cx, cy), (rx, ry) = geometry
        t = math.hypot((x - cx) / rx, (y - cy) / ry)
    else:
        (cx, cy), start = geometry
        t = ((math.degrees(math.atan2(x - cx, -(y - cy))) - start) % 360.0) / 360.0
    return mix(stops, t, repeating)

html = ['<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}'
        '.s{position:absolute;width:100px;height:100px;overflow:hidden}.b{width:400px;height:20000px}</style>']
checks = []
for index, (name, css, scroll, sharp, definition) in enumerate(cases):
    left, top = 100 * (index % 4), 100 * (index // 4)
    html.append('<div class="s" style="left:%dpx;top:%dpx" data-x="%d" data-y="%d"><div class="b" style="background:%s"></div></div>'
                % (left, top, scroll[0], scroll[1], css))
    for x in (3, 27, 50, 73, 96):
        for y in (4, 29, 50, 71, 95):
            box = (scroll[0] + x + 0.5, scroll[1] + y + 0.5)
            want = expect(definition, *box)
            # A hard edge within a pixel of the place is not compared.
            if sharp and any(max(abs(a - b) for a, b in zip(want, expect(definition, box[0] + ox, box[1] + oy))) > 3
                             for ox in (-1, 0, 1) for oy in (-1, 0, 1)):
                continue
            checks.append((name, left + x, top + y, want))
html.append('<script>document.querySelectorAll(".s").forEach(function (s) { s.scrollLeft = +s.dataset.x; s.scrollTop = +s.dataset.y; });</script>')
open(work + '/page.html', 'w').write('\n'.join(html))
with open(work + '/checks', 'w') as f:
    for name, x, y, want in checks:
        f.write('%s %d %d %.3f %.3f %.3f\n' % (name, x, y, *want))
counts = {}
for name, *_ in checks:
    counts[name] = counts.get(name, 0) + 1
if len(counts) != len(cases) or min(counts.values()) < 5:
    sys.exit('too few places compared: %r' % counts)

# Sixteen large pictures first, whose textures take the room, then a box over them with a conic gradient.
def png(path, width, height, color):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    rows = (b'\0' + bytes(color) * width) * height
    with open(path, 'wb') as f:
        f.write(b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
                + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))

full = ['<!DOCTYPE html><style>body{margin:0;overflow:hidden}img{position:absolute;top:0}'
        '.s{position:absolute;left:0;top:100px;width:400px;height:200px;overflow:hidden}'
        '.b{width:380px;height:20000px;margin-top:-9000px;'
        'background:conic-gradient(at 50% 9200px, #f00, #0f0, #00f, #f00)}</style>']
for index in range(16):
    png('%s/full-%d.png' % (work, index), 1024, 1024 if index < 15 else 960, ((index * 40) % 256, (index * 90) % 256, 200))
    full.append('<img src="full-%d.png" style="left:%dpx">' % (index, index * 20))
full.append('<div class="s"><div class="b"></div></div>')
open(work + '/full.html', 'w').write(''.join(full))
definition = ('conic', ((190, 9200), 0), False, [(0, RED), (1 / 3, GREEN), (2 / 3, BLUE), (1, RED)])
with open(work + '/checks-full', 'w') as f:
    for x in (3, 60, 130, 250, 320, 376):
        for y in (104, 130, 160, 190, 230, 260):
            f.write('full %d %d %.3f %.3f %.3f\n' % (x, y, *expect(definition, x + 0.5, y - 100 + 9000 + 0.5)))
PY

check() {
	/usr/bin/python3 -I - "$1" "$2" "$3" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
_, size, _, pixels = data.split(b'\n', 3)
width = int(size.split()[0])
bad = {}
worst = 0
total = 0
for line in open(sys.argv[3]):
    name, x, y, r, g, b = line.split()
    at = (int(y) * width + int(x)) * 3
    got = tuple(pixels[at:at + 3])
    off = max(abs(a - float(v)) for a, v in zip(got, (r, g, b)))
    worst = max(worst, off)
    total += 1
    # Within 3 of the definition (the page's channels are whole, the definition's are not).
    if off > 3.5:
        bad.setdefault(name, []).append('(%s,%s) got %s want (%s, %s, %s)' % (x, y, got, r, g, b))
for name, places in bad.items():
    print('%s %s: %d places off, %s' % (sys.argv[2], name, len(places), places[0]))
print('%s: %d places, worst %.1f off' % (sys.argv[2], total, worst))
sys.exit(1 if bad else 0)
PY
}

for mode in render render-gpu; do
	if ! timeout 120 "$browser" --$mode --settle-ms=500 --width=400 --height=400 --output="$work/$mode.ppm" "$work/page.html" 2> "$work/$mode.log"; then
		echo "$mode: did not draw"
		status=1
		continue
	fi
	check "$work/$mode.ppm" "$mode" "$work/checks" || status=1
done

# The ramp drawn after pictures that leave no room for a texture of its own.
for mode in render render-gpu; do
	if ! timeout 120 "$browser" --$mode --settle-ms=500 --width=400 --height=300 --output="$work/full-$mode.ppm" "$work/full.html" 2> "$work/full-$mode.log"; then
		echo "full textures $mode: did not draw"
		status=1
		continue
	fi
	check "$work/full-$mode.ppm" "full textures $mode" "$work/checks-full" || status=1
done

# A large gradient's paint makes its ramp, not the box's pixels.
for gradient in 'linear-gradient(170deg, #f00, #00f)' 'radial-gradient(circle, #f00, #00f)' 'conic-gradient(#f00, #00f)'; do
	cat > "$work/big.html" <<HTML
<!DOCTYPE html><style>body{margin:0}div{width:400px;height:200000px;background:$gradient}</style><div></div>
HTML
	timeout 120 "$browser" --render --stats --settle-ms=500 --width=100 --height=100 --output="$work/big.ppm" "$work/big.html" > "$work/big.log" 2>&1
	pixels=$(grep 'STATS drawn' "$work/big.log" | tr ' ' '\n' | sed -n 's/^paint\.gradient\.pixels=//p' | tail -n 1)
	painted=$(grep -c 'STATS drawn' "$work/big.log")
	if [ -z "$pixels" ] || [ "$pixels" -gt 200000 ] || [ "$pixels" -eq 0 ]; then
		echo "$gradient: ${pixels:-no} gradient pixels of $painted drawing"
		status=1
	else
		echo "$gradient: $pixels gradient pixels"
	fi
done

# Two scenes that differ only in the geometry of a gradient's ramp are told apart.
. "$root/tests/browser-host-heap.sh"
objects=$build/obj/userland/desktop/libbrowser
if ! heap_flags=$(browser_host_heap_flags "$build"); then
	echo "no heap stamp under $build"
	status=1
elif [ ! -d "$objects" ] || ! archive=$(mktemp -d "$work/objects.XXXXXX")/libobjects.a ||
    ! find "$objects" "$build/obj/userland/desktop/libwebp" -name '*.o' -print0 | xargs -0 ar rcs "$archive"; then
	echo "no objects under $objects"
	status=1
elif ! $CC -std=gnu17 -O1 -Wall -Wextra -Werror -D_GNU_SOURCE $heap_flags -I"$root/apps/keiland/include" -I"$build/include" -I"$root" -I"$root/userland/desktop/libbrowser" \
    "$root/tests/browser-gradient-ramp-host-test.c" "$archive" -L"$build/lib" -lkeiland -ltruetype -ljpeg -lpng -lz -lgif \
    -lvulkan -lm -lpthread -ldl -Wl,-rpath,"$build/lib" -Wl,-rpath-link,"$build/lib" -o "$work/alike"; then
	echo "the scene test DID NOT BUILD"
	status=1
else
	timeout 120 "$work/alike" || status=1
fi

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
