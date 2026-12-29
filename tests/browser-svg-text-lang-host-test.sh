#!/bin/sh
# Checks that SVG text picks its glyph forms by its language as HTML text does: lang or xml:lang on the text, on
# the <svg>, or on an HTML ancestor, and in an SVG drawn as an image.  Japanese and Chinese forms of the same
# characters differ, so the rows are compared pixel by pixel.  Needs a Japanese and a Chinese face.
# Last line: browser-svg-text-lang-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-svg-text-lang-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
[ -x "$browser" ] || { echo "browser-svg-text-lang-host-test: FAIL (build)"; exit 1; }
mkdir -p "$root/build/tmp" || exit 1
if [ $# -ge 1 ] && [ -n "$1" ]; then
	work=$1
	mkdir -p "$work" || exit 1
else
	work=$(mktemp -d "$root/build/tmp/browser-svg-text-lang.XXXXXX") || exit 1
fi

/usr/bin/python3 -I - "$work" <<'PY'
import sys
work = sys.argv[1]
text = "\u76f4\u9aa8\u6d77"
def svg(attrs, text_attrs, extra=""):
    return ('<svg %s xmlns="http://www.w3.org/2000/svg" width="200" height="60">'
            '<text x="0" y="48" font-size="48" %s>%s</text></svg>' % (attrs, text_attrs, text))
for name, lang in (("ja", "ja"), ("zh", "zh-CN")):
    with open("%s/%s.svg" % (work, name), "w", encoding="utf-8") as out:
        out.write(svg('xml:lang="%s"' % lang, ""))
rows = [
    '<div lang="ja">%s</div>' % text,
    '<div lang="zh-CN">%s</div>' % text,
    svg('lang="ja"', ""),
    '<div lang="ja">%s</div>' % svg("", ""),
    svg("", 'lang="ja"'),
    svg("", 'xml:lang="ja"'),
    svg("", 'lang="zh-CN"'),
    '<img src="ja.svg">',
    '<img src="zh.svg">',
]
with open("%s/page.html" % work, "w", encoding="utf-8") as out:
    out.write('<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}'
              'div.row{position:absolute;left:0;width:200px;height:60px;overflow:hidden;font:48px/60px sans-serif}'
              'svg,img{display:block}</style>')
    for index, row in enumerate(rows):
        out.write('<div class="row" style="top:%dpx">%s</div>' % (index * 60, row))
PY

timeout 60 "$browser" --render --output="$work/page.ppm" --width=200 --height=540 "$work/page.html" > "$work/out" 2>&1 ||
	{ cat "$work/out"; echo "browser-svg-text-lang-host-test: FAIL (render)"; exit 1; }

if /usr/bin/python3 -I - "$work/page.ppm" <<'PY'
import sys
data = open(sys.argv[1], "rb").read()
fields = []
at = 0
while len(fields) < 4:
    while data[at] in b" \t\r\n":
        at += 1
    start = at
    while data[at] not in b" \t\r\n":
        at += 1
    fields.append(data[start:at])
at += 1
width = int(fields[1])
pixels = data[at:]
def row(index):
    return pixels[index * 60 * width * 3:(index + 1) * 60 * width * 3]
def differ(a, b):
    return sum(1 for x, y in zip(row(a), row(b)) if abs(x - y) > 64)
failed = 0
def check(name, good):
    global failed
    print("%s %s" % (name, "ok" if good else "FAIL"))
    if not good:
        failed = 1
# The Japanese and Chinese forms of the HTML rows differ (else the host has no face to tell them apart).
check("html-ja-differs-from-html-zh", differ(0, 1) > 50)
for index, name in ((2, "svg-lang"), (3, "html-ancestor"), (4, "text-lang"), (5, "text-xml-lang")):
    check(name, differ(index, 6) > 50 and differ(index, 0) < differ(index, 1))
check("svg-zh", differ(6, 1) < differ(6, 0))
check("image-ja-differs-from-image-zh", differ(7, 8) > 50)
check("image-zh", differ(8, 1) < differ(8, 0))
sys.exit(failed)
PY
then
	echo "browser-svg-text-lang-host-test: PASS"
	exit 0
fi
echo "browser-svg-text-lang-host-test: FAIL"
exit 1
