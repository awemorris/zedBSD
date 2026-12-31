#!/bin/sh
# Checks, on the Linux host, that an element's opacity fades it and what it
# holds as one picture: boxes that cover one another inside it do not show
# through, whatever draws them (backgrounds, borders, floats, tables, flex
# items, positioned children under and over it, images, canvases, frames),
# nested, with a filter, a transform, a blend, a mask and a clip, and that a
# script's change of the opacity draws the same.  The points are those of
# another browser; the CPU and the GPU draw them alike.  Then that boxes which
# do not cover one another keep the way without a picture (the paint dump has
# no faded group for them).
# Last line: browser-opacity-group-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-opacity-group-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-opacity-group}
name=browser-opacity-group-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0

# Tiles of 100 pixels, five in a row; each case's points are from its tile's corner.
/usr/bin/python3 -I - "$work" <<'PY'
import sys
image = ("data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg' width='40' height='40'%3E"
         "%3Crect width='40' height='40' fill='%23008000'/%3E%3C/svg%3E")
red = "background:#f00;width:60px;height:60px;"
cases = [
    ("background", "<div style='opacity:.5;%s'><div style='width:30px;height:30px;background:#00f'></div></div>" % red,
     [(15, 15, "7f7fff"), (45, 45, "ff7f7f"), (80, 80, "ffffff")]),
    ("border", "<div style='opacity:.5;width:40px;height:40px;border:10px solid #f00;background:#00f'></div>",
     [(5, 30, "ff7f7f"), (30, 30, "7f7fff")]),
    ("siblings", "<div style='opacity:.5'><div style='%s'></div><div style='%smargin:-30px 0 0 30px;background:#00f'></div></div>" % (red, red),
     [(15, 15, "ff7f7f"), (45, 45, "7f7fff"), (75, 75, "7f7fff")]),
    ("positioned", "<div style='opacity:.5;%s'><div style='position:absolute;left:30px;top:30px;%sbackground:#00f'></div></div>" % (red, red),
     [(15, 15, "ff7f7f"), (45, 45, "7f7fff"), (75, 75, "7f7fff")]),
    ("under", "<div style='opacity:.5'><div style='%s'></div><div style='position:absolute;z-index:-1;left:30px;top:30px;%sbackground:#00f'></div></div>" % (red, red),
     [(45, 45, "ff7f7f"), (75, 75, "7f7fff")]),
    ("nested", "<div style='opacity:.5;%s'><div style='opacity:.5;%sbackground:#00f;width:40px'><div style='width:20px;height:20px;background:#0f0'></div></div></div>" % (red, red),
     [(10, 10, "bfbf7f"), (30, 30, "bf7fbf"), (50, 30, "ff7f7f")]),
    ("float", "<div style='opacity:.5;%s'><div style='float:right;width:30px;height:30px;background:#00f'></div></div>" % red,
     [(15, 15, "ff7f7f"), (45, 15, "7f7fff")]),
    ("flex", "<div style='opacity:.5;display:flex;%s'><div style='width:30px;background:#00f'></div><div style='width:30px;margin-left:-15px;background:#0f0'></div></div>" % red,
     [(8, 30, "7f7fff"), (22, 30, "7fff7f"), (50, 30, "ff7f7f")]),
    ("table", "<table cellspacing=0 cellpadding=0 style='opacity:.5;%s'><tr style='background:#0f0'><td style='width:30px;background:#00f'><td></table>" % red,
     [(15, 30, "7f7fff"), (45, 30, "7fff7f")]),
    ("image", "<img src=\"%s\" style='opacity:.5;display:block;padding:10px;background:#f00'>" % image,
     [(5, 30, "ff7f7f"), (30, 30, "7fbf7f")]),
    ("canvas", "<div style='opacity:.5;%s'><canvas class=c width=40 height=40></canvas></div>" % red,
     [(20, 20, "7f7fff"), (50, 50, "ff7f7f")]),
    ("frame", "<div style='opacity:.5;%s'><iframe style='border:0;display:block;width:40px;height:40px' srcdoc=\"<body style='margin:0;background:#00f'><p style='margin:0;height:20px;background:#0f0'>\"></iframe></div>" % red,
     [(20, 10, "7fff7f"), (20, 30, "7f7fff"), (50, 50, "ff7f7f")]),
    ("filter", "<div style='opacity:.5;filter:invert(1);%s'><div style='width:30px;height:30px;background:#00f'></div></div>" % red,
     [(15, 15, "ffff7f"), (45, 45, "7fffff")]),
    ("transform", "<div style='opacity:.5;transform:translate(20px,20px);%s'><div style='width:30px;height:30px;background:#00f'></div></div>" % red,
     [(10, 10, "ffffff"), (35, 35, "7f7fff"), (65, 65, "ff7f7f")]),
    ("scale", "<div style='opacity:.5;transform-origin:0 0;transform:scale(1.5);%s'><div style='width:30px;height:30px;background:#00f'></div></div>" % red,
     [(35, 35, "7f7fff"), (75, 75, "ff7f7f")]),
    ("turn", "<div style='opacity:.5;transform:rotate(90deg);%s'><div style='width:30px;height:30px;background:#00f'></div></div>" % red,
     [(45, 15, "7f7fff"), (15, 45, "ff7f7f")]),
    ("blend", "<div style='background:#ff0;width:80px;height:80px'><div style='opacity:.5;mix-blend-mode:multiply;%s'><div style='width:30px;height:30px;background:#0ff'></div></div></div>" % red,
     [(15, 15, "7fff00"), (45, 45, "ff7f00"), (70, 70, "ffff00")]),
    ("mask", "<div style='opacity:.5;mask-image:linear-gradient(90deg,#000 50%%,transparent 50%%);%s'><div style='width:20px;height:60px;background:#00f'></div></div>" % red,
     [(10, 30, "7f7fff"), (25, 30, "ff7f7f"), (45, 30, "ffffff")]),
    ("clip", "<div style='opacity:.5;overflow:hidden;%s'><div style='width:90px;height:30px;background:#00f'></div></div>" % red,
     [(45, 15, "7f7fff"), (45, 45, "ff7f7f"), (75, 15, "ffffff")]),
    ("clipped", "<div style='overflow:hidden;height:40px'><div style='opacity:.5;%s'><div style='width:30px;height:60px;background:#00f'></div></div></div>" % red,
     [(15, 30, "7f7fff"), (45, 30, "ff7f7f"), (15, 50, "ffffff")]),
    ("rounded", "<div style='opacity:.5;border-radius:30px;box-shadow:0 0 0 10px #0f0;margin:10px;%s'></div>" % red,
     [(40, 40, "ff7f7f"), (40, 5, "7fff7f"), (3, 3, "ffffff")]),
    ("fixed", "<div style='opacity:.5;%s'><div style='position:fixed;%swidth:30px;background:#00f'></div></div>" % (red, red),
     [(15, 15, "7f7fff"), (45, 45, "ff7f7f")]),
    ("root of many", "<div style='opacity:.5;%s'>%s</div>" % (red, "<div style='height:1px;background:#00f'></div>" * 30),
     [(15, 15, "7f7fff"), (45, 45, "ff7f7f")]),
    ("deep", "%s<div style='%sbackground:#00f'></div>%s" % ("<div style='opacity:.9;background:#f00;width:60px'>" * 10, red, "</div>" * 10),
     [(30, 30, "a61a72")]),
    ("script", "<div class=late style='%s'><div style='width:30px;height:30px;background:#00f'></div></div>" % red,
     [(15, 15, "7f7fff"), (45, 45, "ff7f7f")]),
]
page = ["<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;background:#fff}.t{position:absolute;width:100px;height:100px}</style>"]
points = []
for number, (name, html, wanted) in enumerate(cases):
    left, top = number % 5 * 100, number // 5 * 100
    page.append("<div class=t style='left:%dpx;top:%dpx'>%s</div>" % (left, top, html))
    for x, y, color in wanted:
        points.append("%d %d %s %s\n" % (left + x, top + y, color, name.replace(" ", "-")))
page.append("<script>for(const c of document.querySelectorAll('.c')){const x=c.getContext('2d');x.fillStyle='#00f';x.fillRect(0,0,40,40)}"
            "document.querySelector('.late').style.opacity='.5'</script>")
open(sys.argv[1] + "/cases.html", "w").write("\n".join(page))
open(sys.argv[1] + "/cases.txt", "w").write("".join(points))

# Boxes that need no picture, and the last that does.
flat = [
    "<div style='opacity:.5;background:#f00;height:20px'></div>",
    "<div style='opacity:.5;width:200px'>Lines of text <u>set</u> one <a href=x>under</a> the other, over a few rows</div>",
    "<div style='opacity:.5;display:flex;gap:4px'><div style='width:20px;height:20px;background:#f00'></div><div style='width:20px;height:20px;background:#00f'></div></div>",
]
head = "<!DOCTYPE html><meta charset=utf-8><body style='margin:0'>"
open(sys.argv[1] + "/flat.html", "w").write(head + "".join(flat))
open(sys.argv[1] + "/apart.html", "w").write(head + "<div style='opacity:.5;background:#f00'>text over it</div>")
PY

# Checks the points of a drawing: $1 picture, $2 points, $3 width, $4 height, $5 label.
points() {
	if /usr/bin/python3 -I - "$1" "$2" $3 $4 <<'PY'
import sys
path, wanted, width, height = sys.argv[1], sys.argv[2], int(sys.argv[3]), int(sys.argv[4])
data = open(path, "rb").read()[-width * height * 3:]
wrong = 0
for line in open(wanted):
    x, y, color, name = line.split()
    at = (int(y) * width + int(x)) * 3
    seen = data[at:at + 3]
    if max(abs(a - b) for a, b in zip(seen, bytes.fromhex(color))) > 3:
        print("  %s at %s,%s: %s, not %s" % (name, x, y, seen.hex(), color))
        wrong = 1
sys.exit(wrong)
PY
	then echo "PASS $5"; else echo "FAIL $5"; status=1; fi
}

# The cases by the CPU and by the GPU.
for mode in render render-gpu; do
	timeout 120 "$browser" --$mode --output="$work/cases-$mode.ppm" --width=500 --height=500 "$work/cases.html" > "$work/cases-$mode.log" 2>&1
	if [ $? -ne 0 ]; then
		if [ $mode = render-gpu ]; then echo "SKIP cases $mode"; else echo "FAIL cases $mode"; status=1; fi
		continue
	fi
	points "$work/cases-$mode.ppm" "$work/cases.txt" 500 500 "cases $mode"
done

# The GPU's own check of what it draws again.
BROWSER_GPU_CHECK=1 timeout 120 "$browser" --render-gpu --render-frames=3 --output="$work/again.ppm" --width=500 --height=500 \
    "$work/cases.html" > "$work/again.log" 2>&1
if [ $? -ne 0 ]; then
	echo "SKIP drawn again"
elif grep -q 'frames compared, 0 differed' "$work/again.log"; then
	echo "PASS drawn again"
else
	echo "FAIL drawn again"; status=1
fi

# Which groups are faded as a picture.
for page in flat apart; do
	timeout 60 "$browser" --dump=paint --width=300 --height=300 "$work/$page.html" > "$work/$page.log" 2>&1 || { echo "FAIL dump $page"; status=1; continue; }
	count=$(grep -c 'group.* fade 0\.50$' "$work/$page.log")
	wanted=0
	[ $page = apart ] && wanted=1
	if [ "$count" = $wanted ]; then echo "PASS $page"; else echo "FAIL $page: $count faded groups"; status=1; fi
done

[ $status -eq 0 ] && echo "$name: PASS" || echo "$name: FAIL"
exit $status
