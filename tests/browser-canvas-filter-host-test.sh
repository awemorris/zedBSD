#!/bin/sh
# Checks the filter of canvas 2D: the colors each function gives, a blur's
# edge under a transform and beside a clip, a drop shadow from outside the
# canvas, the filter before the shadow and the global alpha, every kind of
# drawing, and the values the attribute takes.
# Last line: browser-canvas-filter-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-filter-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
name=browser-canvas-filter-host-test
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-filter.XXXXXX") || exit 1
fi
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html><meta charset="utf-8">
<style>#styled { color: rgb(0, 0, 255); }</style><canvas id="styled" width="100" height="60"></canvas>
<script>
function R(n, v) { console.log('RES ' + n + '=' + v); }
function fresh(options, w, h) { var c = document.createElement('canvas'); c.width = w || 100; c.height = h || 60; return c.getContext('2d', options); }
function at(x, px, py) { var p = x.getImageData(px, py, 1, 1).data; return p[0] + ' ' + p[1] + ' ' + p[2] + ' ' + p[3]; }
function row(x, py, from, to) { var d = x.getImageData(from, py, to - from, 1).data, o = []; for (var i = 3; i < d.length; i += 4) o.push(d[i]); return o.join(' '); }
function T(n, f) { try { R(n, f()); } catch (e) { R(n, 'ERR ' + e.message); } }
['brightness(1.5)', 'brightness(0.3)', 'contrast(2)', 'contrast(0)', 'grayscale(1)', 'grayscale(0.4)', 'hue-rotate(90deg)', 'invert(1)', 'invert(.3)', 'opacity(.5)', 'saturate(3)', 'sepia(1)', 'sepia(.5)', 'brightness(2) invert(1)', 'invert(1) brightness(2)', 'grayscale()', 'drop-shadow(5px 0 0 red)', 'url(#none) invert(1)'].forEach(function (f, i) {
  T('color' + i, function () { var x = fresh(); x.filter = f; x.fillStyle = 'rgba(200,100,40,0.6)'; x.fillRect(10, 10, 40, 40); return at(x, 30, 30); });
});
T('blur2', function () { var x = fresh(); x.filter = 'blur(2px)'; x.fillRect(-300, -300, 350, 900); return row(x, 30, 40, 60); });
T('blur5scaled', function () { var x = fresh(); x.scale(4, 4); x.filter = 'blur(5px)'; x.fillRect(-100, -100, 112.5, 300); return row(x, 30, 30, 70); });
T('dropblur', function () { var x = fresh(); x.filter = 'drop-shadow(30px 0 3px red)'; x.fillRect(5, 5, 20, 40); return at(x, 10, 20) + '/' + at(x, 45, 20) + '/' + at(x, 35, 20); });
T('outside', function () { var x = fresh(); x.filter = 'drop-shadow(200px 0 0 red)'; x.fillRect(-190, 10, 30, 20); return at(x, 5, 15) + '/' + at(x, 20, 15); });
T('clip', function () { var x = fresh(); x.beginPath(); x.rect(30, 0, 20, 60); x.clip(); x.filter = 'blur(5px)'; x.fillRect(0, 0, 30, 60); return row(x, 30, 26, 52); });
T('shadow', function () { var x = fresh(); x.filter = 'invert(1)'; x.shadowColor = 'red'; x.shadowOffsetX = 40; x.fillStyle = 'rgba(200,100,40,0.6)'; x.fillRect(5, 5, 20, 20); return at(x, 10, 10) + '/' + at(x, 50, 10); });
T('both', function () { var x = fresh(); x.filter = 'drop-shadow(0 20px 0 blue)'; x.shadowColor = 'red'; x.shadowOffsetX = 30; x.fillStyle = 'lime'; x.fillRect(5, 5, 15, 15); return at(x, 10, 10) + '/' + at(x, 10, 30) + '/' + at(x, 40, 10) + '/' + at(x, 40, 30); });
T('alpha', function () { var x = fresh(); x.filter = 'contrast(2) opacity(.5)'; x.globalAlpha = .5; x.fillStyle = 'rgba(200,100,40,0.6)'; x.fillRect(5, 5, 20, 20); return at(x, 10, 10); });
T('image', function () { var i = fresh(null, 20, 20); i.fillStyle = '#c86428'; i.fillRect(0, 0, 20, 20); var x = fresh(); x.filter = 'invert(1)'; x.drawImage(i.canvas, 5, 5); return at(x, 10, 10); });
T('text', function () { var x = fresh(null, 200, 100); x.font = '60px sans-serif'; x.filter = 'invert(1)'; x.fillText('I', 20, 70); var d = x.getImageData(0, 0, 200, 100).data, a = 0; for (var i = 0; i < d.length; i += 4) if (d[i + 3] === 255 && d[i] === 255) a++; return a > 50; });
T('path', function () { var x = fresh(); x.filter = 'invert(1)'; x.beginPath(); x.arc(30, 30, 20, 0, 7); x.fill(); return at(x, 30, 30); });
T('clear', function () { var x = fresh(); x.fillRect(0, 0, 100, 60); x.filter = 'blur(5px)'; x.clearRect(10, 10, 20, 20); return at(x, 10, 15) + '/' + at(x, 9, 15); });
T('copy', function () { var x = fresh(); x.fillRect(0, 0, 100, 60); x.filter = 'invert(1)'; x.globalCompositeOperation = 'copy'; x.fillRect(10, 10, 20, 20); return at(x, 15, 15) + '/' + at(x, 50, 50); });
T('current', function () { var x = styled.getContext('2d'); x.filter = 'drop-shadow(30px 0 0 currentcolor)'; x.fillStyle = 'red'; x.fillRect(5, 5, 20, 20); return x.filter; });
T('em', function () { var x = fresh(); x.font = '20px serif'; x.filter = 'drop-shadow(2em 0 0 red)'; x.font = '5px serif'; x.fillRect(5, 5, 20, 20); return at(x, 50, 10); });
T('attr', function () { var x = fresh(), o = [x.filter]; ['blur(4px)', ' INVERT( 1 ) ', '', 'inherit', 'blur(-1px)', 'blur(3)', 'none blur(1px)', 'zzz(1)', null, undefined, 5].forEach(function (v) { x.filter = v; o.push(x.filter); }); x.save(); x.filter = 'sepia()'; o.push(x.filter); x.restore(); o.push(x.filter); x.filter = 'none'; o.push(x.filter); x.filter = 'blur()'; o.push(x.filter); x.reset(); o.push(x.filter, 'filter' in OffscreenCanvasRenderingContext2D.prototype); return o.join('|'); });
</script>
HTML

# The values of the pixels: they may differ a little.
cat > "$work/want.txt" <<'TEXT'
color0=255 150 60 153
color1=60 30 12 153
color2=255 72 0 153
color3=127 127 127 153
color4=117 117 117 153
color5=167 107 70 153
color6=40 148 33 153
color7=55 155 215 153
color8=157 117 92 153
color9=201 101 40 76
color10=255 67 0 153
color11=163 145 113 153
color12=182 123 77 153
color13=0 55 175 153
color14=110 255 255 153
color15=117 117 117 153
color16=216 71 29 214
color17=55 155 215 153
blur2=255 255 255 255 255 252 242 223 191 150 105 64 32 13 3 0 0 0 0 0
blur5scaled=255 255 255 255 255 255 255 255 255 254 252 248 243 235 226 213 197 179 159 138 117 96 76 58 42 29 20 12 7 3 1 0 0 0 0 0 0 0 0 0
dropblur=0 0 0 255/255 0 0 255/255 0 0 143
outside=0 0 0 0/255 0 0 255
clip=0 0 0 0 117 96 76 58 42 29 20 12 7 3 1 0 0 0 0 0 0 0 0 0 0 0
shadow=55 155 215 153/255 0 0 153
both=0 255 0 255/0 0 255 255/255 0 0 255/255 0 0 255
alpha=255 67 0 38
image=55 155 215 255
text=true
path=255 255 255 255
clear=0 0 0 0/0 0 0 255
copy=255 255 255 255/0 0 0 0
current=drop-shadow(30px 0 0 currentcolor)
em=255 0 0 255
attr=none|blur(4px)| INVERT( 1 ) | INVERT( 1 ) | INVERT( 1 ) | INVERT( 1 ) | INVERT( 1 ) | INVERT( 1 ) | INVERT( 1 ) | INVERT( 1 ) | INVERT( 1 ) | INVERT( 1 ) |sepia()| INVERT( 1 ) |none|blur()|none|true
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
    # Numbers: eight levels of difference are allowed.
    if re.fullmatch(r'[0-9 ,/]+', want):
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
