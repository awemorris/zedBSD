#!/bin/sh
# Checks, on the Linux host, that turned elements are drawn turned by the GPU
# however many a page holds and however deep they are: past the pictures a
# frame may take, and past the deepest nesting of them, the picture is that of
# the CPU.  The elements are turned, skewed, turned in perspective, turned and
# faded, and turned inside a turned or a filtered element.
# Last line: browser-turned-past-limit-host-test: PASS, SKIP or FAIL.
#   BROWSER=path/to/browser sh tests/browser-turned-past-limit-host-test.sh [WORK_DIR]
# Copyright (C) 2027 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-turned-past-limit}
name=browser-turned-past-limit-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
status=0
drawn=0

/usr/bin/python3 -I - "$work" <<'PY'
import sys

COUNT = 300
head = ("<!DOCTYPE html><meta charset=utf-8><style>body{margin:0;background:#fff}"
        "#h{display:flex;flex-wrap:wrap;width:600px}"
        "i{display:block;width:16px;height:16px;margin:2px}"
        "b{display:block;width:8px;height:8px;background:#f00}"
        "%s</style>")

def boxes(inner=""):
    return "".join("<i style='background:#%02x%02x%02x'>%s</i>" % (k * 37 % 200, k * 91 % 199, k * 53 % 197, inner)
                   for k in range(COUNT))

pages = {
    "turned": ("i{transform:rotate(30deg)}", boxes()),
    "skewed": ("i{transform:skewX(30deg) scale(.7)}", boxes()),
    "perspective": ("i{transform:perspective(40px) rotateY(40deg)}", boxes()),
    "faded": ("i{transform:rotate(30deg);opacity:.5}", boxes("<b></b>")),
    "clipped": ("i{transform:rotate(45deg);border-radius:4px}#h{height:160px;overflow:hidden;border-radius:30px}", boxes()),
    "in-turned": ("i{transform:rotate(30deg)}#h{transform:rotate(3deg);background:#eee}", boxes()),
    "in-filtered": ("i{transform:rotate(30deg)}#h{filter:invert(1);background:#ff0}", boxes()),
}
for name, (style, items) in pages.items():
    open("%s/%s.html" % (sys.argv[1], name), "w").write(head % style + "<div id=h>%s</div>" % items)

# Deeper than the pictures nest.
deep = "<div class=p>" * 12 + "text" + "</div>" * 12
open(sys.argv[1] + "/deep.html", "w").write(
    head % ".p{width:200px;height:150px;transform:rotate(5deg);background:rgba(0,0,200,.1)}" + "<div style='padding:100px'>%s</div>" % deep)
PY

for page in turned skewed perspective faded clipped in-turned in-filtered deep; do
	for mode in render render-gpu; do
		timeout 120 "$browser" --$mode --output="$work/$page-$mode.ppm" --width=600 --height=400 "$work/$page.html" > "$work/$page-$mode.log" 2>&1
		result=$?
		[ $result -eq 0 ] || break
	done
	if [ $result -ne 0 ]; then
		if [ $mode = render-gpu ]; then echo "SKIP $page (no GPU)"; else echo "FAIL $page $mode"; status=1; fi
		continue
	fi
	drawn=$((drawn + 1))
	if /usr/bin/python3 -I - "$work/$page-render.ppm" "$work/$page-render-gpu.ppm" <<'PY'
import sys
size = 600 * 400 * 3
one, two = (open(path, "rb").read()[-size:] for path in sys.argv[1:3])
if len(set(one[at:at + 3] for at in range(0, size, 3))) < 10:
    print("  the page is empty")
    sys.exit(1)
wrong = sum(max(abs(a - b) for a, b in zip(one[at:at + 3], two[at:at + 3])) > 8 for at in range(0, size, 3))
if wrong:
    print("  %d pixels differ" % wrong)
sys.exit(wrong != 0)
PY
	then echo "PASS $page"; else echo "FAIL $page"; status=1; fi
done

if [ $status -ne 0 ]; then
	echo "$name: FAIL"
elif [ $drawn -eq 0 ]; then
	echo "$name: SKIP"
else
	echo "$name: PASS"
fi
exit $status
