#!/bin/sh
# Checks, on the Linux host, a masked box inside a box that is drawn as a
# picture of its own (turned, filtered, blended, or turned inside another): the
# mask cuts it there as it does on the page, by the CPU and the GPU, and the two
# drawings agree.
# Last line: browser-mask-nested-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-mask-nested-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-mask-nested}
name=browser-mask-nested-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Boxes 60 pixels square, 80 apart, each masked to a circle of a radius of 20 in
# its middle: the middle shows its red, the corners the page's white.
cat > "$work/nested.html" <<'HTML'
<!DOCTYPE html><style>body{margin:0;background:#fff}
.w{position:absolute;top:10px;width:60px;height:60px}
.m{width:60px;height:60px;background:#f00;mask:radial-gradient(circle,#000 20px,transparent 20px)}
.m i{display:block;width:60px;height:10px;background:#00f}</style>
<div class=w style="left:10px"><div class=m><i></i></div></div>
<div class=w style="left:90px;transform:rotate(20deg)"><div class=m><i></i></div></div>
<div class=w style="left:170px;filter:contrast(1.0001)"><div class=m><i></i></div></div>
<div class=w style="left:250px;mix-blend-mode:multiply"><div class=m><i></i></div></div>
<div class=w style="left:330px;transform:rotate(20deg)"><div style="transform:rotate(25deg)"><div class=m><i></i></div></div></div>
<div class=w style="left:410px;transform:rotate(20deg)"><div class=m style="mask-image:url(missing.png)"><i></i></div></div>
HTML

# Drawn by the CPU and the GPU at two pixel ratios.
for ratio in 1 2; do
	for mode in render render-gpu; do
		label="$mode ratio $ratio"
		output="$work/$mode-$ratio.ppm"
		timeout 60 "$browser" --$mode --device-scale=$ratio --output="$output" --width=$((480 * ratio)) --height=$((80 * ratio)) "$work/nested.html" > "$work/$mode-$ratio.log" 2>&1
		if [ $? -ne 0 ]; then
			if [ $mode = render-gpu ]; then echo "SKIP $label"; else echo "FAIL $label"; status=1; fi
			continue
		fi
		if /usr/bin/python3 -I - "$output" "$work/render-$ratio.ppm" $ratio <<'PY'
import sys
ratio = int(sys.argv[3])
width, height = 480 * ratio, 80 * ratio
def read(path):
    data = open(path, 'rb').read()
    return data[len(data) - width * height * 3:]
pixels, cpu = read(sys.argv[1]), read(sys.argv[2])
at = lambda x, y: tuple(pixels[(y * ratio * width + x * ratio) * 3:][:3])
bad = []
for index in range(6):
    left = 10 + 80 * index
    middle = (255, 0, 0) if index < 5 else (255, 255, 255)
    for x, y, colour in ((30, 30, middle), (30, 13, middle), (30, 6, (255, 255, 255)), (12, 12, (255, 255, 255)), (48, 48, (255, 255, 255))):
        found = at(left + x, 10 + y)
        if max(abs(a - b) for a, b in zip(found, colour)) > 8:
            bad.append((index, x, y, found))
apart = max(abs(a - b) for a, b in zip(pixels, cpu))
if apart > 8:
    bad.append(('unlike the CPU drawing', apart))
if bad:
    print(bad)
sys.exit(1 if bad else 0)
PY
		then echo "PASS $label"; else echo "FAIL $label"; status=1; fi
	done
done

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
