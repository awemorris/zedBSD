#!/bin/sh
# Checks the shadows of canvas 2D (shadowColor, shadowBlur, shadowOffsetX and
# shadowOffsetY): the edge of a blurred shadow, its place and color for every
# kind of drawing, a shape outside the canvas or the clip, the compositing,
# and the values the attributes take.
# Last line: browser-canvas-shadow-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-shadow-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-shadow-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-shadow.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<script>
function R(n, v) { console.log('RES ' + n + '=' + v); }
function fresh(options, w, h) { var c = document.createElement('canvas'); c.width = w || 100; c.height = h || 60; return c.getContext('2d', options); }
function at(x, px, py) { var p = x.getImageData(px, py, 1, 1).data; return p[0] + ' ' + p[1] + ' ' + p[2] + ' ' + p[3]; }
function row(x, py, from, to) { var d = x.getImageData(from, py, to - from, 1).data, o = []; for (var i = 3; i < d.length; i += 4) o.push(d[i]); return o.join(' '); }
function shade(x, blur, ox, oy, color) { x.shadowColor = color || 'black'; x.shadowBlur = blur; x.shadowOffsetX = ox; x.shadowOffsetY = oy; }
function T(n, f) { try { R(n, f()); } catch (e) { R(n, 'ERR ' + e.message); } }
[1, 2, 4, 5, 10, 20, 40].forEach(function (b) { T('blur' + b, function () { var x = fresh(null, 400, 300); shade(x, b, 200, 0); x.fillRect(-300, -300, 300, 900); return row(x, 150, 200 - 30, 200 + 30); }); });
T('rect', function () { var x = fresh(); shade(x, 0, 20, 10, 'rgba(255,0,0,.5)'); x.fillStyle = 'rgba(0,0,255,.4)'; x.globalAlpha = .5; x.fillRect(10, 10, 30, 20); return [at(x, 15, 15), at(x, 35, 25), at(x, 55, 35)]; });
T('frac', function () { var x = fresh(); shade(x, 0, 20.5, 0); x.fillRect(10, 10, 10, 20); return row(x, 15, 28, 43); });
T('scale', function () { var x = fresh(); x.scale(2, 2); shade(x, 0, 20, 0, 'red'); x.fillRect(5, 5, 5, 5); return at(x, 35, 15) + '/' + at(x, 45, 15); });
T('outside', function () { var x = fresh(); shade(x, 0, 1000, 0, 'red'); x.fillRect(-990, 10, 20, 20); return at(x, 5, 15) + '/' + at(x, 15, 15) + '/' + at(x, 35, 15); });
T('clip', function () { var x = fresh(); x.beginPath(); x.rect(30, 0, 20, 60); x.clip(); shade(x, 0, 30, 0, 'red'); x.fillRect(5, 10, 15, 20); return at(x, 10, 15) + '/' + at(x, 40, 15) + '/' + at(x, 52, 15); });
T('path', function () { var x = fresh(); shade(x, 0, 30, 5, 'red'); x.beginPath(); x.arc(20, 20, 10, 0, 7); x.fill(); return at(x, 20, 20) + '/' + at(x, 50, 25); });
T('path2d', function () { var x = fresh(); shade(x, 0, 30, 5, 'red'); var p = new Path2D(); p.arc(20, 20, 10, 0, 7); x.fill(p); x.shadowOffsetX = -30; x.translate(60, 0); x.stroke(p); return at(x, 20, 20) + '/' + at(x, 50, 25) + '/' + at(x, 40, 25); });
T('stroke', function () { var x = fresh(); shade(x, 0, 0, 20, 'red'); x.lineWidth = 6; x.beginPath(); x.moveTo(10, 10); x.lineTo(60, 14); x.stroke(); x.strokeRect(70, 5, 20, 20); return at(x, 30, 32) + '/' + at(x, 80, 25) + '/' + at(x, 80, 15) + '/' + at(x, 80, 45); });
T('gradient', function () { var x = fresh(); shade(x, 0, 40, 0, 'red'); var g = x.createLinearGradient(0, 0, 40, 0); g.addColorStop(0, 'rgba(0,0,255,1)'); g.addColorStop(1, 'rgba(0,0,255,0)'); x.fillStyle = g; x.fillRect(0, 0, 40, 60); return at(x, 10, 10) + '/' + at(x, 50, 10) + '/' + at(x, 70, 10); });
T('image', function () { var i = fresh(null, 20, 20); i.fillStyle = 'rgba(0,200,0,.5)'; i.fillRect(0, 0, 10, 20); var x = fresh(); shade(x, 0, 30, 0, 'red'); x.drawImage(i.canvas, 5, 5); return at(x, 8, 8) + '/' + at(x, 38, 8) + '/' + at(x, 48, 8); });
T('imageScaled', function () { var i = fresh(null, 20, 20); i.fillStyle = '#0c0'; i.fillRect(0, 0, 20, 20); var x = fresh(); shade(x, 0, 50, 0, 'red'); x.drawImage(i.canvas, 5, 5, 40, 40); return at(x, 25, 25) + '/' + at(x, 75, 25); });
T('pattern', function () { var i = fresh(null, 4, 4); i.fillStyle = '#0c0'; i.fillRect(0, 0, 2, 4); var x = fresh(); shade(x, 0, 40, 0, 'red'); x.fillStyle = x.createPattern(i.canvas, 'repeat'); x.fillRect(0, 0, 40, 40); return [0, 1, 2, 3, 40, 41, 42, 43].map(function (n) { return at(x, n, 10); }).join('/'); });
T('destover', function () { var x = fresh(); x.fillStyle = '#0f0'; x.fillRect(0, 0, 30, 60); x.globalCompositeOperation = 'destination-over'; shade(x, 0, 10, 0, 'red'); x.fillStyle = 'blue'; x.fillRect(15, 0, 40, 40); return at(x, 20, 10) + '/' + at(x, 32, 10) + '/' + at(x, 60, 10); });
T('copy', function () { var x = fresh(); x.fillRect(0, 0, 100, 60); x.globalCompositeOperation = 'copy'; shade(x, 0, 30, 0, 'red'); x.fillStyle = 'blue'; x.fillRect(5, 5, 20, 20); return at(x, 10, 10) + '/' + at(x, 40, 10) + '/' + at(x, 90, 50); });
T('opaque', function () { var x = fresh({ alpha: false }); shade(x, 0, 30, 0, 'rgba(255,0,0,.5)'); x.fillStyle = 'blue'; x.fillRect(5, 5, 20, 20); return at(x, 10, 10) + '/' + at(x, 40, 10) + '/' + at(x, 90, 50); });
T('huge', function () { var x = fresh(); shade(x, 0, 1e30, 0, 'red'); x.fillRect(5, 5, 20, 20); return at(x, 10, 10); });
T('none', function () { var x = fresh(); shade(x, 0, 0, 0, 'red'); x.fillStyle = 'rgba(0,0,255,.5)'; x.fillRect(5, 5, 20, 20); return at(x, 10, 10); });
T('clear', function () { var x = fresh(); x.fillRect(0, 0, 100, 60); shade(x, 0, 30, 0, 'red'); x.clearRect(5, 5, 20, 20); return at(x, 10, 10) + '/' + at(x, 40, 10); });
T('text', function () { var x = fresh(null, 200, 100); x.font = '60px sans-serif'; shade(x, 0, 100, 0, 'red'); x.fillText('I', 20, 70); var d = x.getImageData(0, 0, 200, 100).data, a = 0, b = 0; for (var i = 0; i < d.length; i += 4) { if (d[i + 3] === 255) { if (d[i] === 255) b++; else a++; } } return (a > 50) + ' ' + (a === b); });
T('attr', function () { var x = fresh(), o = [x.shadowColor, x.shadowBlur, x.shadowOffsetX, x.shadowOffsetY]; x.shadowBlur = .1; o.push(x.shadowBlur); x.shadowBlur = 5; [-1, NaN, Infinity, 'x'].forEach(function (v) { x.shadowBlur = v; }); o.push(x.shadowBlur); x.shadowOffsetX = -3; x.shadowOffsetX = Infinity; o.push(x.shadowOffsetX); x.shadowColor = 'rgba(1,2,3,.5)'; x.shadowColor = 'zzz'; x.shadowColor = x.createLinearGradient(0, 0, 1, 1); o.push(x.shadowColor); x.save(); x.shadowColor = 'red'; x.shadowBlur = 9; o.push(x.shadowColor); x.restore(); o.push(x.shadowColor, x.shadowBlur); x.shadowBlur = 1e300; o.push(x.shadowBlur); x.reset(); o.push(x.shadowColor, x.shadowBlur, x.shadowOffsetX, 'shadowBlur' in OffscreenCanvasRenderingContext2D.prototype, 'shadowColor' in OffscreenCanvasRenderingContext2D.prototype); return o.join('|'); });
T('offscreen', function () { var x = new OffscreenCanvas(60, 20).getContext('2d'); shade(x, 0, 30, 0, 'red'); x.fillRect(5, 5, 10, 10); return at(x, 40, 10); });
</script>
HTML

# The values of the pixels: the edges of the blurs and the colors may differ a little.
cat > "$work/want.txt" <<'TEXT'
blur1=255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 43 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
blur2=255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 238 174 82 18 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
blur4=255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 253 245 227 195 152 104 61 29 11 3 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
blur5=255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 253 246 234 213 183 147 109 73 43 22 10 3 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
blur10=255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 255 254 252 248 244 238 229 219 206 191 174 156 138 118 100 82 65 50 37 27 18 12 8 4 2 1 1 1 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0
blur20=255 255 255 255 255 255 254 253 252 251 249 247 245 242 239 236 232 227 222 216 210 203 195 187 179 170 161 152 142 133 123 114 104 95 86 77 69 61 53 46 40 34 29 24 20 17 14 11 9 7 5 4 3 2 1 1 1 1 1 1
blur40=237 235 233 231 228 226 223 220 218 215 211 208 205 201 197 193 189 185 181 177 172 168 163 159 154 149 145 140 135 130 126 121 116 111 107 102 97 93 88 84 79 75 71 67 63 59 55 51 48 45 41 38 36 33 30 28 25 23 21 19
rect=0 0 255 51,72 0 183 71,255 0 0 26
frac=0 0 128 255 255 255 255 255 255 255 255 255 128 0 0
scale=255 0 0 255/0 0 0 0
outside=0 0 0 0/255 0 0 255/0 0 0 0
clip=0 0 0 0/255 0 0 255/0 0 0 0
path=0 0 0 255/255 0 0 255
path2d=0 0 0 255/255 0 0 255/255 0 0 245
stroke=255 0 0 255/0 0 0 255/0 0 0 0/255 0 0 255
gradient=0 0 255 188/255 0 0 188/251 0 0 61
image=0 199 0 128/255 0 0 128/0 0 0 0
imageScaled=0 204 0 255/255 0 0 255
pattern=0 204 0 255/0 204 0 255/0 0 0 0/0 0 0 0/255 0 0 255/255 0 0 255/0 0 0 0/0 0 0 0
destover=0 255 0 255/255 0 0 255/255 0 0 255
copy=0 0 255 255/0 0 0 0/0 0 0 0
opaque=0 0 255 255/128 0 0 255/0 0 0 255
huge=0 0 0 255
none=0 0 255 128
clear=0 0 0 0/0 0 0 255
text=true true
offscreen=255 0 0 255
attr=rgba(0, 0, 0, 0)|0|0|0|0.10000000149011612|5|-3|rgba(1, 2, 3, 0.5)|#ff0000|rgba(1, 2, 3, 0.5)|5|3.4028234663852886e+38|rgba(0, 0, 0, 0)|0|0|true|true
TEXT

"$browser" --run --settle-ms=2000 "$work/page.html" > "$work/page.log" 2>&1 || { echo "$name: FAIL (run)"; exit 1; }

/usr/bin/python3 - "$work/page.log" "$work/want.txt" <<'PY'
import re
import sys

# Each line of the page is a name and its value.
got = {}
for line in open(sys.argv[1], encoding='utf-8', errors='replace'):
    if line.startswith('RES '):
        key, value = line[4:].rstrip('\n').split('=', 1)
        got[key] = value
bad = 0
for line in open(sys.argv[2], encoding='utf-8'):
    key, want = line.rstrip('\n').split('=', 1)
    have = got.get(key, 'no value')
    # Numbers: eight levels of difference are allowed; a blur of one pixel only has to soften the edge.
    if key == 'blur1':
        numbers = [int(v) for v in have.split()] if have != 'no value' else []
        good = any(0 < v < 255 for v in numbers) and numbers[0] == 255 and numbers[-1] == 0
    elif re.fullmatch(r'[0-9 ,/]+', want):
        a = [int(v) for v in re.findall(r'[0-9]+', have)]
        b = [int(v) for v in re.findall(r'[0-9]+', want)]
        good = len(a) == len(b) and all(abs(a[i] - b[i]) <= 8 for i in range(len(b)))
    else:
        good = have == want
    if not good:
        bad += 1
        print('FAIL %s: got %s want %s' % (key, have, want))
sys.exit(1 if bad else 0)
PY
if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
fi
echo "$name: FAIL"
exit 1
