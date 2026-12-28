#!/bin/sh
# Checks that rounded clips one inside another all cut in the GPU renderer as
# they do in the CPU renderer: two clips that cut opposite corners, four at
# one box and clips at fractions of a pixel, one a band inside another, and a
# filtered group and a backdrop filter inside two clips.  Each page is drawn
# by --render and by --render-gpu on Mesa's software Vulkan (lavapipe), and no
# channel of a pixel may differ by more than 2.  Without lavapipe the last
# line is SKIP.
# Last line: browser-nested-round-clip-host-test: PASS, FAIL or SKIP.
#   BROWSER=path/to/browser sh tests/browser-nested-round-clip-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.." || exit 2
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
fonts=$root/userland/desktop/fonts
icd=/usr/share/vulkan/icd.d/lvp_icd.json
work=${1:-$root/build/tmp/browser-nested-round-clip}
name=browser-nested-round-clip-host-test

[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
[ -f "$icd" ] || { echo "$name: SKIP (lavapipe is missing: $icd)"; exit 0; }
mkdir -p "$work/home" || exit 1
VK_ICD_FILENAMES=$icd
VK_DRIVER_FILES=$icd
XDG_DATA_HOME=$work/home
XDG_CONFIG_HOME=$work/home
XDG_CACHE_HOME=$work/home
export VK_ICD_FILENAMES VK_DRIVER_FILES XDG_DATA_HOME XDG_CONFIG_HOME XDG_CACHE_HOME

# Each page starts with this line: the body without a margin, every box placed.
head='<!doctype html><style>body{margin:0;background:#dde}div{position:absolute}</style>'

# Two clips, one cutting the top left corner and the other the bottom right one.
cat > "$work/opposite.html" <<HTML
$head
<div style="left:20px;top:20px;width:600px;height:400px;border-top-left-radius:150px;overflow:hidden">
<div style="left:0;top:0;width:600px;height:400px;border-bottom-right-radius:130px;overflow:hidden">
<div style="left:0;top:0;width:600px;height:400px;border-radius:6px;background:#c33"></div></div></div>
HTML

# Clips at fractions of a pixel, and four at one box that each cut a corner.
cat > "$work/fraction.html" <<HTML
$head
<div style="left:20.4px;top:20.6px;width:400.3px;height:300.7px;border-radius:12px;overflow:hidden;background:#fff">
<div style="left:3.3px;top:3.4px;width:390.2px;height:200.5px;border-radius:12px 4px 80px 0;overflow:hidden">
<div style="left:0;top:0;width:390.2px;height:200.5px;background:#c33"></div></div></div>
<div style="left:20px;top:340px;width:400px;height:300px;border-radius:100px 0 0 0;overflow:hidden">
<div style="left:0;top:0;width:400px;height:300px;border-radius:0 50px 0 0/0 100px 0 0;overflow:hidden">
<div style="left:0;top:0;width:400px;height:300px;border-radius:0 0 80px 0;overflow:hidden">
<div style="left:0;top:0;width:400px;height:300px;border-radius:0 0 0 60px;overflow:hidden">
<div style="left:0;top:0;width:400px;height:300px;background:linear-gradient(90deg,#06c,#fc0)"></div></div></div></div></div>
HTML

# One clip a band inside another, with rectangles, a gradient and text in them.
cat > "$work/padding.html" <<HTML
$head
<div style="left:20px;top:20px;width:400px;height:300px;border-radius:12px;overflow:hidden;background:#fff">
<div style="left:8px;top:8px;width:384px;height:200px;border-radius:10px;overflow:hidden">
<div style="left:0;top:0;width:384px;height:200px;background:#c33"></div>
<div style="left:100px;top:0;width:284px;height:200px;background:linear-gradient(90deg,#06c,#fc0)"></div></div></div>
<div style="left:20px;top:340px;width:400px;height:300px;border-radius:60px;overflow:hidden;background:#fff">
<div style="left:10px;top:10px;width:380px;height:280px;border-radius:30px;overflow:hidden">
<div style="left:0;top:0;width:380px;height:280px;background:#36c;color:#ff0;font-size:60px;line-height:50px">nested text nested text nested text nested text nested text nested</div></div></div>
HTML

# A filtered group, composed inside two clips that cut opposite corners.
cat > "$work/filter.html" <<HTML
$head
<div style="left:20px;top:20px;width:400px;height:300px;border-radius:150px 0 0 0;overflow:hidden">
<div style="left:0;top:0;width:400px;height:300px;border-radius:0 0 130px 0;overflow:hidden">
<div style="left:0;top:0;width:400px;height:300px;filter:grayscale(1)">
<div style="left:0;top:0;width:400px;height:150px;background:#e22"></div>
<div style="left:0;top:150px;width:400px;height:150px;background:#22e"></div></div></div></div>
HTML

# A backdrop filter inside the same two clips.
cat > "$work/backdrop.html" <<HTML
$head
<div style="left:20px;top:20px;width:400px;height:300px;border-radius:150px 0 0 0;overflow:hidden">
<div style="left:0;top:0;width:400px;height:300px;border-radius:0 0 130px 0;overflow:hidden">
<div style="left:0;top:0;width:400px;height:300px;background:linear-gradient(90deg,#f80,#08f)">
<div style="left:0;top:0;width:400px;height:300px;backdrop-filter:invert(1)"></div></div></div></div>
HTML

status=0
for page in opposite fraction padding filter backdrop; do
	# Both renderers draw the page.
	drawn=1
	for way in render render-gpu; do
		timeout 60 "$browser" --$way --output="$work/$page-$way.ppm" --width=800 --height=700 --settle-ms=300 \
		    --font="$fonts/mahora/Mahora-Regular.ttf" --mono-font="$fonts/jetbrains-mono/JetBrainsMono-Regular.ttf" \
		    --fallback-font="$fonts/droid-sans-fallback/DroidSansFallbackFull.ttf" "$work/$page.html" \
		    > "$work/$page-$way.log" 2>&1 || drawn=0
	done
	if [ $drawn -eq 0 ]; then
		echo "FAIL $page: not drawn"
		status=1
		continue
	fi

	# The pictures are the same, and not blank.
	if ! /usr/bin/python3 -I - "$work/$page-render.ppm" "$work/$page-render-gpu.ppm" "$page" <<'PY'
import sys
size = 800 * 700 * 3
cpu = open(sys.argv[1], 'rb').read()[-size:]
gpu = open(sys.argv[2], 'rb').read()[-size:]
apart = sum(1 for at in range(0, size, 3) if any(abs(cpu[at + c] - gpu[at + c]) > 2 for c in range(3)))
colours = len({cpu[at:at + 3] for at in range(0, size, 3)})
fine = len(cpu) == size and len(gpu) == size and apart == 0 and colours >= 3
print('%s %s: %d pixels apart, %d colours' % ('PASS' if fine else 'FAIL', sys.argv[3], apart, colours))
sys.exit(0 if fine else 1)
PY
	then
		status=1
	fi
done

[ "$status" -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit "$status"
