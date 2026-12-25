#!/bin/sh
# Checks synthetic bold and oblique rendering on canvas 2D when a web font
# declares only a regular face, that an explicit bold/italic face is not
# double-synthesized, and that dynamic font changes work.
# Last line: browser-canvas-font-synthesis-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-canvas-font-synthesis-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
if [ -n "${1:-}" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	mkdir -p "$root/build/tmp" || exit 1
	work=$(mktemp -d "$root/build/tmp/browser-canvas-font-synthesis.XXXXXX") || exit 1
fi
name=browser-canvas-font-synthesis-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }

font=/usr/share/fonts/truetype/dejavu/DejaVuSerif.ttf
[ -r "$font" ] || { echo "$name: FAIL (missing font $font)"; exit 1; }

cat > "$work/page.html" <<HTML
<!DOCTYPE html><meta charset="utf-8">
<style>
body { margin: 0; background: #fff; }
@font-face { font-family: R; src: url($font); font-weight: 400; font-style: normal; }
@font-face { font-family: B; src: url($font); font-weight: 700; font-style: normal; }
@font-face { font-family: I; src: url($font); font-weight: 400; font-style: italic; }
</style>
<canvas id="c" width="500" height="120" style="display:block"></canvas>
<script>
Promise.all([
  document.fonts.load('30px R'),
  document.fonts.load('bold 30px B'),
  document.fonts.load('italic 30px I')
]).then(function() {
  var x = document.getElementById('c').getContext('2d');
  x.fillStyle = '#000';
  x.font = '30px R'; x.fillText('Hill', 5, 40);
  x.font = 'bold 30px R'; x.fillText('Hill', 100, 40);
  x.font = 'italic 30px R'; x.fillText('Hill', 200, 40);
  x.font = 'bold 30px B'; x.fillText('Hill', 300, 40);
  x.font = 'italic 30px I'; x.fillText('Hill', 400, 40);
  setTimeout(function() {
    x.font = 'bold 30px R'; x.fillText('Hill', 5, 100);
    x.font = 'italic 30px R'; x.fillText('Hill', 100, 100);
  }, 30);
});
</script>
HTML

"$browser" --render --output="$work/out.ppm" --width=500 --height=120 --settle-ms=800 "$work/page.html" >/dev/null 2>&1 || { echo "$name: FAIL (render)"; exit 1; }

/usr/bin/python3 - "$work/out.ppm" <<'PY'
import sys
data = open(sys.argv[1], 'rb').read()
i = 0; tokens = []
while len(tokens) < 4:
    while data[i:i+1] in b' \t\r\n': i += 1
    if data[i:i+1] == b'#':
        while data[i:i+1] != b'\n': i += 1
        continue
    j = i
    while data[j:j+1] not in b' \t\r\n': j += 1
    tokens.append(data[i:j]); i = j
i += 1
w, h = int(tokens[1]), int(tokens[2])
px = data[i:]

def stats(x0, x1, y0, y1):
    ink = 0
    top_xs, bot_xs = [], []
    ymid1 = y0 + (y1 - y0) * 0.42
    ymid2 = y0 + (y1 - y0) * 0.58
    for y in range(y0, y1):
        for x in range(x0, x1):
            o = (y * w + x) * 3
            dark = 255 - px[o]
            if dark > 32:
                ink += dark
                if y < ymid1: top_xs.append(x)
                if y > ymid2: bot_xs.append(x)
    tm = sum(top_xs) / len(top_xs) if top_xs else 0.0
    bm = sum(bot_xs) / len(bot_xs) if bot_xs else 0.0
    return ink, tm - bm

reg_ink, reg_slant = stats(0, 95, 0, 60)
bold_ink, bold_slant = stats(95, 195, 0, 60)
ital_ink, ital_slant = stats(195, 295, 0, 60)
exp_bold_ink, _ = stats(295, 395, 0, 60)
exp_ital_ink, exp_ital_slant = stats(395, 495, 0, 60)
dyn_bold_ink, _ = stats(0, 95, 60, 120)
dyn_ital_ink, dyn_ital_slant = stats(95, 195, 60, 120)

bad = 0
if not (reg_ink > 20000 and bold_ink > reg_ink * 1.25):
    print('FAIL bold ink', reg_ink, bold_ink); bad += 1
if not (ital_slant - reg_slant > 2.5):
    print('FAIL italic slant', reg_slant, ital_slant); bad += 1
if not (abs(exp_bold_ink - reg_ink) < reg_ink * 0.05):
    print('FAIL explicit bold should not double-synthesize', reg_ink, exp_bold_ink); bad += 1
if not (abs(exp_ital_slant - reg_slant) < 1.0):
    print('FAIL explicit italic should not double-slant', reg_slant, exp_ital_slant); bad += 1
if not (dyn_bold_ink > reg_ink * 1.25):
    print('FAIL dyn bold', reg_ink, dyn_bold_ink); bad += 1
if not (dyn_ital_slant - reg_slant > 2.5):
    print('FAIL dyn italic', reg_slant, dyn_ital_slant); bad += 1
sys.exit(bad)
PY

if [ $? -eq 0 ]; then
	echo "$name: PASS"
	exit 0
else
	echo "$name: FAIL"
	exit 1
fi
