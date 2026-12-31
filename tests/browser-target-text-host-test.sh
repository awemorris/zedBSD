#!/bin/sh
# Checks the painting of the text a URL names by the ::target-text rules: the
# default colors when no rule gives a color or a ground, the colors of the
# rules and their inheritance, the order with ::selection and ::highlight(),
# currentcolor taking the color of the layer below, getComputedStyle, and,
# with tests/browser-target-text-host-test.c, that a change of what a rule
# matches or gives is drawn where the page names text, and that nothing is
# painted again where it does not.
# Last line: browser-target-text-host-test: PASS or FAIL.
#   sh tests/browser-target-text-host-test.sh [WORK_DIR]
# BUILD is the engine's build directory (build/browser-linux).
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
name=browser-target-text-host-test
build=${BUILD:-build/browser-linux}
work=${1:-$root/build/tmp/browser-target-text}
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
export TMPDIR="$work" HOME="$work/home" XDG_DATA_HOME="$work/home/data" XDG_CACHE_HOME="$work/home/cache" XDG_CONFIG_HOME="$work/home/config"
export ZEDBSD_DIRECT_PYTHON=1
mkdir -p "$HOME" || exit 1
make -f apps/browser/linux/Makefile -j3 MIKUSCAPE_LINUX_BUILD="$build" browser >"$work/make.log" 2>&1 ||
	{ echo "$name: FAIL (engine build, see $work/make.log)"; exit 1; }
lib=$build/lib
${CC:-cc} -std=gnu11 -D_GNU_SOURCE -O1 -g -Wall -Wextra -Werror \
    -Iapps/keiland/include -I. tests/browser-target-text-host-test.c \
    userland/tests/browser-threads/threads-posix.c -lpthread \
    -L"$lib" -lbrowser -Wl,-rpath,"$root/$lib" -Wl,-rpath-link,"$lib" -o "$work/test" ||
	{ echo "$name: FAIL (build)"; exit 1; }

# The drawn pixels of pages loaded with a text directive, and the pages of the changes.
/usr/bin/python3 -I - "$root/$build/bin/browser" "$work" <<'PY' || { echo "$name: FAIL"; exit 1; }
import os, subprocess, sys

browser, work = sys.argv[1:3]
W = 640
failed = 0

STYLE = ('<!DOCTYPE html><meta charset="utf-8"><style>html,body{margin:0;padding:0;background:#fff;color:#000}'
         'p,div{margin:0;font:40px/60px monospace}</style>')
GROUND = (228, 213, 255)
BLACK = (0, 0, 0)
WHITE = (255, 255, 255)
RED = (255, 0, 0)
LIME = (0, 255, 0)
GREEN = (0, 128, 0)
BLUE = (0, 0, 255)
YELLOW = (255, 255, 0)

def write(case, text):
    path = os.path.join(work, case + ".html")
    with open(path, "w", encoding="utf-8") as file:
        file.write(text)
    return path

def render(case, body, style="", script="", fragment=""):
    text = STYLE + '<style>' + style + '</style>' + body
    if script:
        text += '<script>' + script + '</script>'
    url = "file://" + write(case, text)
    if fragment:
        url += "#" + fragment
    ppm = os.path.join(work, case + ".ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    subprocess.run([browser, "--render", "--settle-ms=300", "--output=" + ppm, "--width=%d" % W, "--height=60", url],
                   cwd=work, capture_output=True, timeout=60)
    with open(ppm, "rb") as file:
        return file.read().split(b"\n", 3)[3]

def pixel(data, x, y):
    at = (y * W + x) * 3
    return tuple(data[at:at + 3])

def near(a, b):
    return all(abs(x - y) <= 8 for x, y in zip(a, b))

def count(data, color, left=0, right=W):
    return sum(1 for y in range(60) for x in range(left, right) if near(pixel(data, x, y), color))

def check(label, ok, detail=""):
    global failed
    if ok:
        print("PASS %s" % label)
    else:
        print("FAIL %s: %s" % (label, detail))
        failed = 1

def colors(label, data, seen, unseen, left=0, right=W):
    wrong = ["no %r" % (color,) for color in seen if count(data, color, left, right) == 0]
    wrong += ["%d of %r" % (count(data, color, left, right), color) for color in unseen if count(data, color, left, right) != 0]
    check(label, not wrong, "; ".join(wrong))

X = '<p>XXXXXXXXXX</p>'
named = ':~:text=XXXXXXXXXX'

# The width of a character: the ground of ten of them.
data = render("none", X, fragment=named)
colors("no rule: the default ground and black", data, [GROUND, BLACK], [RED, LIME, BLUE])
ground = [x for x in range(W) if near(pixel(data, x, 2 + next(y for y in range(60) if near(pixel(data, 1, y), GROUND))), GROUND)]
cw = (ground[-1] + 1) / 10.0
plain_black = count(data, BLACK)

data = render("empty", X, style="::target-text{}", fragment=named)
colors("an empty rule keeps the default", data, [GROUND, BLACK], [RED, LIME, BLUE])
data = render("underline", X, style="::target-text{text-decoration:underline}", fragment=named)
colors("an underline keeps the default colors", data, [GROUND, BLACK], [RED, LIME, BLUE])
check("an underline is drawn", count(data, BLACK) > plain_black, "%d black, %d without" % (count(data, BLACK), plain_black))

# A color alone takes the default ground away, inherited into a span.
data = render("color", '<p>XX <span>XXXX</span> XX</p>', style="p::target-text{color:#f00}", fragment=":~:text=XXXX")
colors("a color inherited into a span", data, [RED, BLACK], [GROUND])

data = render("inherit", '<div><span>XXXX</span></div>', style="div::target-text{background:#0f0}span::target-text{color:#00f}",
              fragment=":~:text=XXXX")
colors("a ground from above, a color of its own", data, [LIME, BLUE], [GROUND, BLACK])

# A selection is over the named text and a custom highlight under it.
words = '<p id="t">XXXX XXXX XXXX</p>'
ranges = ("var t=document.getElementById('t').firstChild,s=new Range(),h=new Range();"
          "s.setStart(t,0);s.setEnd(t,4);getSelection().addRange(s);"
          "h.setStart(t,5);h.setEnd(t,14);CSS.highlights.set('a',new Highlight(h));")
data = render("order", words, style="p::target-text{background:#0f0}::selection{background:#ff0}::highlight(a){background:#00f}",
              script=ranges, fragment=":~:text=XXXX%20XXXX")
colors("the selection over the named text", data, [YELLOW], [LIME, BLUE], 2, int(4 * cw) - 2)
colors("the named text over a custom highlight", data, [LIME], [BLUE], int(5 * cw) + 2, int(9 * cw) - 2)
colors("the custom highlight where it alone is", data, [BLUE], [LIME, YELLOW], int(10 * cw) + 2, int(14 * cw) - 2)

# currentcolor in a selection over the named text is the named text's color.
select_all = "var r=new Range();r.selectNodeContents(document.getElementById('t'));getSelection().addRange(r);"
data = render("current", '<p id="t">XXXXXXXXXX</p>',
              style="p::target-text{color:#0f0;background:#f00}p::selection{color:currentColor;background:#008000}",
              script=select_all, fragment=named)
colors("currentcolor takes the color below", data, [LIME, GREEN], [BLACK, RED])

# getComputedStyle gives the rules, not the default.
script = ("var p=document.querySelector('p');function s(){var c=getComputedStyle(p,'::target-text');"
          "console.log('S',c.color,c.backgroundColor)}s();"
          "var y=document.createElement('style');y.textContent='p::target-text{color:red}';document.head.appendChild(y);s()")
path = write("computed", STYLE + X + '<script>' + script + '</script>')
out = subprocess.run([browser, "--run", "--settle-ms=300", "file://" + path + "#" + named], cwd=work, capture_output=True,
                     timeout=60).stdout.decode("utf-8", "replace")
lines = [line for line in out.splitlines() if line.startswith("S ")]
check("getComputedStyle", lines == ["S rgb(0, 0, 0) rgba(0, 0, 0, 0)", "S rgb(255, 0, 0) rgba(0, 0, 0, 0)"], repr(lines))

# The pages of the changes, 100 pixels wide: the pixel (40,20) is in the space between the first two words.
def change(name, fragment, colour, kind, style, script):
    write(name, STYLE + '<style id="s">' + style + '</style><p id="t">X X XXXXXXXX</p><script>setTimeout(function(){' +
          script + '},800)</script>')
    cases.append("%s %s %s %s" % (name, fragment, colour, kind))

cases = []
words = ':~:text=X%20X%20XXXXXXXX'
rule = "document.getElementById('s').sheet.cssRules[0].style"
change("rule-color", words, "0000ff", "redraw", "::target-text{background-color:#0f0}", rule + ".backgroundColor='#00f'")
change("class", words, "0000ff", "redraw", ".on::target-text{background-color:#00f}",
       "document.getElementById('t').className='on'")
# (A change of a sheet's rule lays the page out again whatever it matches, so only a change of what matches is seen.)
change("unnamed-class", "-", "ffffff", "still", ".on::target-text{background-color:#00f}",
       "document.getElementById('t').className='on'")

# The counting of paintings is seen to work: a change of the text's own ground.
change("unnamed-element", "-", "0000ff", "redraw", "p{background-color:#0f0}",
       "document.getElementById('t').style.backgroundColor='#00f'")
with open(os.path.join(work, "cases.txt"), "w") as file:
    file.write("\n".join(cases) + "\n")
sys.exit(failed)
PY

timeout 300 "$work/test" "$work" || { echo "$name: FAIL"; exit 1; }
echo "$name: PASS"
