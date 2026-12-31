#!/bin/sh
# Checks on the Linux host that a clip-path cuts all that is inside its box, wherever the containing block is: absolute,
# fixed and relative children, those with a z-index, those of a scaled box, those a script lets out or moves later, and
# those of a clipped span.  An overflow does not cut what escapes it.  Each case is a box 40 wide with a child 60 wide that
# starts at its left, and the expected spans are the ones Chromium draws.  Then what a clip-path or a clip: rect() cuts off
# is not under the pointer.
# Last line: browser-clip-path-positioned-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-clip-path-positioned-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-clip-path-positioned.XXXXXX")}
name=browser-clip-path-positioned-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$name" <<'PY'
import os, subprocess, sys

work, browser, name = sys.argv[1:4]

# What it checks, the box's style, its child's, and how wide the child shows.
CASES = [
    ("absolute", "clip-path:inset(0)", "position:absolute", 40),
    ("absolute, z-index", "clip-path:inset(0)", "position:absolute;z-index:2", 40),
    ("absolute, under the box", "clip-path:inset(0)", "position:absolute;z-index:-1", 40),
    ("fixed", "clip-path:inset(0)", "position:fixed", 40),
    ("relative", "clip-path:inset(0)", "position:relative", 40),
    ("in a relative box", "clip-path:inset(0);position:relative", "position:absolute", 40),
    ("a box that also hides its overflow", "clip-path:inset(0);overflow:hidden", "position:absolute", 40),
    ("a narrower shape", "clip-path:inset(0 20px 0 0)", "position:absolute", 20),
    ("a polygon", "clip-path:polygon(0 0,40px 0,40px 40px,0 40px)", "position:absolute", 40),
    ("faded", "clip-path:inset(0);opacity:.9", "position:absolute", 40),
    ("scaled", "clip-path:inset(0);transform:scale(.5);transform-origin:0 50%", "position:absolute", 20),
    ("clip: rect()", "position:absolute;clip:rect(0,30px,40px,0)", "position:absolute", 30),
    ("clip: rect() of a box in the flow", "clip:rect(0,30px,40px,0)", "position:absolute", 60),
    ("overflow alone, which it escapes", "overflow:hidden", "position:absolute", 60),
    ("a clip-path set later", "", "position:absolute", 40),
    ("a clip-path taken away later", "clip-path:inset(0)", "position:absolute", 60),
]

# A span 40 wide and high (its padding) that is clipped, in its line: what is in it.
SPANS = [
    ("in a span", '', '<div class="child" style="position:absolute;left:0;top:0"></div>', 40),
    ("in a relative span", 'position:relative', '<div class="child" style="position:absolute;left:0;top:0"></div>', 40),
    ("fixed, in a span", '', '<div class="child" style="position:fixed;margin-top:-20px"></div>', 40),
    ("in a faded span", 'opacity:.9', '<div class="child" style="position:absolute;left:0;top:0"></div>', 40),
    ("in a faded span in a span", '', '<span style="opacity:.9"><div class="child" style="position:absolute;left:0;top:0"></div></span>', 40),
    ("a relative inline block in a span", '', '<span class="child" style="display:inline-block;position:relative;left:-20px;vertical-align:middle;margin-right:-60px"></span>', 40),
    ("in a span with a circle", 'clip-path:circle(15px at 15px 20px)', '<div class="child" style="position:absolute;left:0;top:0"></div>', 30),
]

page = ['<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}',
        '.box{width:40px;height:40px;margin-bottom:10px}.child{width:60px;height:40px;background:#080}'
        '.line{position:relative;height:50px;font-size:0;line-height:40px}.line>span{padding:20px;clip-path:inset(0)}</style>']
for index, (what, box, child, width) in enumerate(CASES):
    page.append('<div style="height:50px"><div class="box" id="b%d" style="%s"><div class="child" style="%s"></div></div></div>' % (index, box, child))

for index, (what, span, child, width) in enumerate(SPANS):
    page.append('<div class="line"><span style="%s">x%s</span></div>' % (span, child))

# The last two rows are green where the points are answered as they must be: inside the clip-path (then the clip: rect()) the
# child, outside it none.
page.append('<div id="hit" style="width:60px;height:40px;margin-bottom:10px"></div><div id="cut" style="width:60px;height:40px"></div><script>')
page.append('''setTimeout(function(){
document.getElementById("b14").style.clipPath="inset(0)";document.getElementById("b15").style.clipPath="none";
function at(x,row){var e=document.elementFromPoint(x,row*50+20);return !!e&&e.className=="child"}
var good=at(30,0)&&!at(50,0)&&at(30,3)&&!at(50,3)&&at(10,7)&&!at(30,7)&&at(10,10)&&!at(30,10)&&at(50,13);
for(var row=%d;row<%d;row++)good=good&&at(20,row)&&!at(50,row);
var cut=at(20,11)&&!at(35,11)&&!at(50,11)&&at(50,12)&&!document.elementsFromPoint(35,11*50+20).some(function(e){return e.id=="b11"});
if(good)document.getElementById("hit").style.background="#080";
if(cut)document.getElementById("cut").style.background="#080"},200)</script>''' % (len(CASES), len(CASES) + len(SPANS)))
with open(os.path.join(work, "page.html"), "w") as out:
    out.write("".join(page))

height = (len(CASES) + len(SPANS) + 2) * 50
picture = os.path.join(work, "page.ppm")
subprocess.run([browser, "--render", "--settle-ms=600", "--width=100", "--height=%d" % height, "--output=" + picture,
                os.path.join(work, "page.html")], check=True, timeout=60, stdout=subprocess.DEVNULL)
with open(picture, "rb") as data:
    assert data.readline().strip() == b"P6"
    width, height = map(int, data.readline().split())
    data.readline()
    pixels = data.read()

failures = 0
for index, (what, box, child, wide) in enumerate(CASES + [(what, "", "", wide) for what, span, child, wide in SPANS] + [("what is under the pointer", "", "", 60), ("under the pointer in a clip: rect()", "", "", 60)]):
    row = index * 50 + 20
    got = [x for x in range(width) if pixels[3 * (row * width + x)] < 128]
    good = got == list(range(wide))
    print("%s: %s (%d wide, expected %d)" % ("ok" if good else "FAIL", what, len(got), wide))
    failures += not good
print("%s: %s" % (name, "PASS" if failures == 0 else "FAIL (%d)" % failures))
sys.exit(failures != 0)
PY
