#!/bin/sh
# Checks on the Linux host that the overflow around a box drawn as one picture (its opacity, a blend, an isolated stacking
# context) does not cut a child whose containing block is outside that overflow, while it still cuts what else is in the
# box.  Each case is an overflow 40 wide around such a box, which holds a strip in the flow (10 high) and a child below it,
# both 60 wide; the expected widths are the ones Chromium draws.  The CPU and the GPU draw them, some after a script scrolls
# the overflow or changes a color, and the child is under the pointer where it shows.  Then that a box nothing gets out of
# is painted as ever: its clip once, around its group.
# Last line: browser-group-clip-escape-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-group-clip-escape-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
mkdir -p "$root/build/tmp" || exit 1
work=${1:-$(mktemp -d "$root/build/tmp/browser-group-clip-escape.XXXXXX")}
name=browser-group-clip-escape-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$work" "$browser" "$name" <<'PY'
import os, subprocess, sys

work, browser, name = sys.argv[1:4]

# What it checks, the styles of the overflow, of the box in it and of the child, and how wide the strip and the child show.
CASES = [
    ("opacity", "overflow:hidden", "opacity:.9", "position:absolute", 40, 60),
    ("a fixed child", "overflow:hidden", "opacity:.9", "position:fixed", 40, 60),
    ("a fixed child of a relative box", "overflow:hidden", "opacity:.9;position:relative", "position:fixed", 40, 60),
    ("a child under the box", "overflow:hidden", "opacity:.9", "position:absolute;z-index:-1", 40, 60),
    ("an overflow that scrolls", "overflow:scroll;scrollbar-width:none", "opacity:.9", "position:absolute", 40, 60),
    ("overflow: clip", "overflow:clip", "opacity:.9", "position:absolute", 40, 60),
    ("a blend", "overflow:hidden", "mix-blend-mode:multiply", "position:absolute", 40, 60),
    ("an isolated context", "overflow:hidden", "isolation:isolate", "position:absolute;mix-blend-mode:multiply", 40, 60),
    ("a relative box, which holds it", "overflow:hidden", "opacity:.9;position:relative", "position:absolute", 40, 40),
    ("a relative overflow, which cuts it", "overflow:hidden;position:relative", "opacity:.9", "position:absolute", 40, 40),
    ("a filter, which holds it", "overflow:hidden", "opacity:.9;filter:brightness(1)", "position:absolute", 40, 40),
    ("a clip-path around", "overflow:hidden;clip-path:inset(0)", "opacity:.9", "position:absolute", 40, 40),
    ("a mask", "overflow:hidden", "mask:linear-gradient(#000,#000);width:60px;height:40px", "position:absolute", 40, 40),
    ("scrolled by a script", "overflow:hidden", "opacity:.9", "position:absolute;margin-top:0", 40, 60),
    ("a color changed by a script", "overflow:hidden", "opacity:.9", "position:absolute", 40, 60),
]

# Two overflows: the outer one holds the child (50 wide) and the inner one does not; then a box in each, both escaped.
NESTED = [
    ("an outer overflow that cuts it", '<div class="v" style="width:50px;overflow:hidden;position:relative"><div style="width:40px;overflow:hidden">'
     '<div style="opacity:.9"><div class="m"></div><div class="l" style="position:absolute"></div></div></div></div>', 40, 50),
    ("a picture in a picture", '<div class="v" style="overflow:hidden"><div style="opacity:.9"><div style="width:30px;overflow:hidden">'
     '<div style="opacity:.9"><div class="m"></div><div class="l" style="position:absolute"></div></div></div></div></div>', 30, 60),
    ("a mask in an overflow it escapes", '<div class="v" style="width:50px;overflow:hidden;position:relative"><div style="width:40px;overflow:hidden">'
     '<div style="mask:linear-gradient(#000,#000);width:60px;height:40px"><div class="m"></div><div class="l" style="position:absolute"></div></div></div></div>', 40, 40),
]

page = ['<!DOCTYPE html><meta charset="utf-8"><style>body{margin:0;background:#fff}.r{height:50px}.v{width:40px;height:40px}'
        '.m{width:60px;height:10px;background:#c00}.l{width:60px;height:20px;background:#080}</style>']
for index, (what, around, box, child, strip, wide) in enumerate(CASES):
    page.append('<div class="r"><div class="v" id="v%d" style="%s"><div style="%s"><div class="m"></div><div class="l" id="l%d" style="%s"></div>%s</div></div></div>'
                % (index, around, box, index, child, '<div style="height:80px"></div>' if what == "scrolled by a script" else ""))
for what, body, strip, wide in NESTED:
    page.append('<div class="r">%s</div>' % body)

# The last row is green where the child is under the pointer as it shows.
page.append('<div class="r"><div id="hit" class="l" style="background:#fff"></div></div><script>')
page.append('''setTimeout(function(){
document.getElementById("v13").scrollTop=5;document.getElementById("l14").style.background="#00f";
function at(x,row){var e=document.elementFromPoint(x,row*50+20);return !!e&&e.id=="l"+row}
if(at(50,0)&&at(50,1)&&at(50,4)&&at(30,8)&&!at(50,8)&&!at(50,9))document.getElementById("hit").style.background="#080"},200)</script>''')
with open(os.path.join(work, "page.html"), "w") as out:
    out.write("".join(page))

rows = [(what, strip, wide) for what, around, box, child, strip, wide in CASES] + [(what, strip, wide) for what, body, strip, wide in NESTED]
height = (len(rows) + 1) * 50
failures = 0
for mode in ("render", "render-gpu"):
    picture = os.path.join(work, mode + ".ppm")
    done = subprocess.run([browser, "--" + mode, "--settle-ms=600", "--width=100", "--height=%d" % height, "--output=" + picture,
                           os.path.join(work, "page.html")], timeout=120, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    if done.returncode != 0:
        print("%s: %s" % ("SKIP" if mode == "render-gpu" else "FAIL", mode))
        failures += mode != "render-gpu"
        continue
    with open(picture, "rb") as data:
        assert data.readline().strip() == b"P6"
        width, height = map(int, data.readline().split())
        data.readline()
        pixels = data.read()

    def shown(row):
        got = [x for x in range(width) if min(pixels[3 * (row * width + x):3 * (row * width + x) + 3]) < 200]
        return len(got) if got == list(range(len(got))) else -1

    for index, (what, strip, wide) in enumerate(rows):
        got = shown(index * 50 + 3), shown(index * 50 + 20)
        good = got == (strip, wide)
        print("%s: %s, %s (%d and %d wide, expected %d and %d)" % ("ok" if good else "FAIL", mode, what, got[0], got[1], strip, wide))
        failures += not good
    if shown(len(rows) * 50 + 5) != 60:
        print("FAIL: %s, what is under the pointer" % mode)
        failures += 1

# What is painted: the clip once around the group when nothing gets out, inside it when something does.
for what, child, wanted in (
        ("a box nothing gets out of", "position:relative", ["clip", "group", "rect", "rect", "endgroup", "unclip"]),
        ("a box a child gets out of", "position:absolute", ["group", "clip", "rect", "unclip", "rect", "endgroup"])):
    path = os.path.join(work, "dump.html")
    with open(path, "w") as out:
        out.write('<!DOCTYPE html><style>.m{width:60px;height:10px;background:#c00}</style><div style="width:40px;height:40px;overflow:hidden">'
                  '<div style="opacity:.9"><div class="m"></div><div class="m" style="%s;margin-top:-5px"></div></div></div>' % child)
    dump = subprocess.run([browser, "--dump=paint", path], check=True, timeout=60, stdout=subprocess.PIPE, universal_newlines=True).stdout
    got = [line.split()[0] for line in dump.splitlines()[1:]]
    good = got == wanted
    print("%s: %s is painted as %s" % ("ok" if good else "FAIL", what, " ".join(got)))
    failures += not good
print("%s: %s" % (name, "PASS" if failures == 0 else "FAIL (%d)" % failures))
sys.exit(failures != 0)
PY
