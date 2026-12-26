#!/bin/sh
# Checks the CSS mask-type property on the Linux host:
# stylesheet rule, class beating presentation attribute, var(), inherit,
# all: unset, dynamic class toggle redraw, getComputedStyle, CSS.supports,
# and style.maskType.
# Last line: browser-svg-mask-type-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-mask-type-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-svg-mask-type.XXXXXX")}
name=browser-svg-mask-type-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

cat > "$work/page.html" <<'HTML'
<!DOCTYPE html>
<meta charset="utf-8">
<style>
  body { margin: 0; background: #fff; --mt: alpha; }
  svg { position: absolute; top: 10px; width: 60px; height: 60px; }
  .alpha-mask { mask-type: alpha; }
  .lum-mask { mask-type: luminance; }
  .var-mask { mask-type: var(--mt); }
  .inh-parent { mask-type: alpha; }
  .inh-mask { mask-type: inherit; }
  .unset-all { all: unset; }
  #js-ok { position: absolute; left: 430px; top: 10px; width: 60px; height: 60px; background: #e00; }
</style>
<body>
<!-- 0: stylesheet .alpha-mask { mask-type: alpha } -->
<svg style="left:10px" width="60" height="60">
  <mask id="m0" class="alpha-mask"><rect width="30" height="60" fill="#000"/></mask>
  <rect width="60" height="60" fill="#f80" mask="url(#m0)"/>
</svg>
<!-- 1: class .lum-mask beats presentation attr mask-type="alpha" -->
<svg style="left:80px" width="60" height="60">
  <mask id="m1" class="lum-mask" mask-type="alpha"><rect width="30" height="60" fill="#000"/></mask>
  <rect width="60" height="60" fill="#e00" mask="url(#m1)"/>
</svg>
<!-- 2: var(--mt) -> alpha -->
<svg style="left:150px" width="60" height="60">
  <mask id="m2" class="var-mask"><rect width="30" height="60" fill="#000"/></mask>
  <rect width="60" height="60" fill="#808" mask="url(#m2)"/>
</svg>
<!-- 3: inherit from parent g with mask-type: alpha -->
<svg style="left:220px" width="60" height="60">
  <g class="inh-parent">
    <mask id="m3" class="inh-mask"><rect width="30" height="60" fill="#000"/></mask>
  </g>
  <rect width="60" height="60" fill="#00e" mask="url(#m3)"/>
</svg>
<!-- 4: all: unset resets mask-type back to luminance -->
<svg style="left:290px" width="60" height="60">
  <mask id="m4" class="alpha-mask unset-all"><rect width="30" height="60" fill="#000"/></mask>
  <rect width="60" height="60" fill="#e00" mask="url(#m4)"/>
</svg>
<!-- 5: dynamic class toggle triggers SVG redraw -->
<svg style="left:360px" width="60" height="60">
  <mask id="m5"><rect width="30" height="60" fill="#000"/></mask>
  <rect width="60" height="60" fill="#080" mask="url(#m5)"/>
</svg>
<!-- 6: JS API verification box (turns green #080 if all assertions pass) -->
<div id="js-ok"></div>
<script>
(function () {
  var ok = true;
  if (!CSS.supports('mask-type', 'alpha')) ok = false;
  if (!CSS.supports('mask-type', 'luminance')) ok = false;
  if (CSS.supports('mask-type', 'bogus')) ok = false;
  if (!CSS.supports('mask-type: alpha')) ok = false;

  var m0 = document.getElementById('m0');
  var m1 = document.getElementById('m1');
  var m2 = document.getElementById('m2');
  var m3 = document.getElementById('m3');
  var m4 = document.getElementById('m4');
  if (getComputedStyle(m0).getPropertyValue('mask-type') !== 'alpha') ok = false;
  if (getComputedStyle(m0).maskType !== 'alpha') ok = false;
  if (getComputedStyle(m1).maskType !== 'luminance') ok = false;
  if (getComputedStyle(m2).maskType !== 'alpha') ok = false;
  if (getComputedStyle(m3).maskType !== 'alpha') ok = false;
  if (getComputedStyle(m4).maskType !== 'luminance') ok = false;

  var probe = document.createElement('div');
  document.body.appendChild(probe);
  if (getComputedStyle(probe).maskType !== 'luminance') ok = false;
  probe.style.maskType = 'alpha';
  if (probe.style.maskType !== 'alpha') ok = false;
  if (getComputedStyle(probe).maskType !== 'alpha') ok = false;
  probe.style.maskType = 'invalid';
  if (probe.style.maskType !== 'alpha') ok = false;
  probe.style.maskType = 'luminance';
  if (getComputedStyle(probe).maskType !== 'luminance') ok = false;

  if (ok)
    document.getElementById('js-ok').style.backgroundColor = '#080';

  document.body.offsetWidth;
  setTimeout(function () {
    document.getElementById('m5').setAttribute('class', 'alpha-mask');
  }, 50);
})();
</script>
</body>
HTML

cat > "$work/check.py" <<'PY'
import sys

data = open(sys.argv[1], 'rb').read()
width, height = 500, 80
pixels = data[len(data) - width * height * 3:]

def at(x, y):
    o = (y * width + x) * 3
    return (pixels[o], pixels[o + 1], pixels[o + 2])

def close(a, b, tol=4):
    return all(abs(a[i] - b[i]) <= tol for i in range(3))

white = (255, 255, 255)
orange = (255, 136, 0)
purple = (136, 0, 136)
blue = (0, 0, 238)
green = (0, 136, 0)

checks = [
    ('0-sheet-alpha-left', 25, 40, orange),
    ('0-sheet-alpha-right', 55, 40, white),
    ('1-class-lum-beats-attr', 95, 40, white),
    ('2-var-alpha-left', 165, 40, purple),
    ('2-var-alpha-right', 195, 40, white),
    ('3-inherit-alpha-left', 235, 40, blue),
    ('3-inherit-alpha-right', 265, 40, white),
    ('4-all-unset-luminance', 305, 40, white),
    ('5-dynamic-class-redraw-left', 375, 40, green),
    ('5-dynamic-class-redraw-right', 405, 40, white),
    ('6-js-api-all-pass', 460, 40, green),
]

bad = []
for label, x, y, expect in checks:
    got = at(x, y)
    if not close(got, expect):
        bad.append(f'{label}: got {got}, expected {expect}')

if bad:
    for line in bad:
        print(line)
    sys.exit(1)
PY

for mode in render render-gpu; do
	out="$work/$mode.ppm"
	if ! "$browser" "--$mode" --output="$out" --width=500 --height=80 "$work/page.html" >/dev/null 2>&1; then
		echo "$name: $mode render failed"
		status=1
		continue
	fi
	if ! /usr/bin/python3 "$work/check.py" "$out"; then
		echo "$name: $mode mismatch"
		status=1
	fi
done

if [ "$status" -eq 0 ]; then
	echo "$name: PASS"
else
	echo "$name: FAIL"
fi
exit "$status"
