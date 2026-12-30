#!/bin/sh
# Checks ::selection (CSS Pseudo-Elements 4 section 3): the colors, lines and
# shadows a page gives its selected text, their inheritance from the elements
# above, the text of inputs and textareas, iframes, what the page reads back of
# them, and that a selection without rules keeps the engine's own blue.
# Last line: browser-selection-color-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-selection-color-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-selection-color}
name=browser-selection-color-host-test
[ -x "$browser" ] || { echo "$name: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1

/usr/bin/python3 -I - "$browser" "$work" "$name" <<'PY'
import html, os, subprocess, sys

browser, work, test_name = sys.argv[1:4]
W = 480
failed = 0

WHITE = (255, 255, 255)
BLACK = (0, 0, 0)
RED = (255, 0, 0)
GREEN = (0, 255, 0)
BLUE = (0, 0, 255)
YELLOW = (255, 255, 0)
MAGENTA = (255, 0, 255)
# The engine's selection color over white.
DEFAULT = (184, 216, 255)

BASE = ('<!doctype html><meta charset=utf-8><style>body{margin:0;font:20px/30px sans-serif;color:#000}'
        'div,input,textarea{height:30px;box-sizing:border-box;width:300px;margin:0;border:0;padding:0;'
        'font:inherit;display:block;outline:0}')

def check(label, ok, detail=""):
    global failed
    if ok:
        print("PASS %s" % label)
    else:
        print("FAIL %s %s" % (label, detail))
        failed = 1

def write(case, text):
    path = os.path.join(work, case + ".html")
    with open(path, "w") as f:
        f.write(text)
    return path

def render(case, text, height=420):
    path = write(case, text)
    ppm = os.path.join(work, case + ".ppm")
    if os.path.exists(ppm):
        os.remove(ppm)
    subprocess.run([browser, "--render", "--settle-ms=400", "--output=" + ppm,
                    "--width=%d" % W, "--height=%d" % height, path], cwd=work, capture_output=True, timeout=120)
    with open(ppm, "rb") as f:
        return f.read().split(b"\n", 3)[3]

def pixel(data, x, y):
    at = (y * W + x) * 3
    return tuple(data[at:at + 3])

def near(a, b, give=6):
    return all(abs(x - y) <= give for x, y in zip(a, b))

def row(data, r):
    return [pixel(data, x, y) for y in range(30 * r, 30 * r + 30) for x in range(0, 200)]

def has(data, r, color, give=6):
    return any(near(p, color, give) for p in row(data, r))

def inked(data, r, want):
    return any(want(p) for p in row(data, r))

def ground(label, data, r, color, give=6):
    got = pixel(data, 1, 30 * r + 6)
    check(label, near(got, color, give), "ground %r, want %r" % (got, color))

reddish = lambda p: p[0] > 200 and p[1] < 80 and p[2] < 80
bluish = lambda p: p[2] > 200 and p[0] < 80 and p[1] < 80
magentaish = lambda p: p[0] > 200 and p[2] > 200 and p[1] < 80
dark = lambda p: max(p) < 80
light = lambda p: min(p) > 225

RULES = ('#a::selection{background:#0f0;color:#f00}#b::selection{color:#f00}#c::selection{background:#00f}'
         '#d::selection{background:transparent}#e::selection{background:rgba(0,0,255,.5)}'
         '#g::selection{color:#fff;background:#000;text-decoration:underline;text-shadow:3px 3px #f00}'
         '#h::selection{background:#0f0 }#h span::selection{color:#00f}#i::selection{background:#ff0;color:#f0f}'
         '#m{-webkit-text-fill-color:#0a0}#m::selection{background:#ff0;color:#f0f}'
         '#n::selection{background:#ff0;-webkit-text-fill-color:#f0f}#o{background:#ccc}'
         '#o::selection{background:#0f08;color:#0008}</style>')
IMAGE = ('<img width=20 height=20 src="data:image/svg+xml,<svg xmlns=\'http://www.w3.org/2000/svg\'>'
         '<rect width=\'20\' height=\'20\' fill=\'red\'/></svg>">')
BODY = ''.join('<div id=%s>%s%s%s HHHHH</div>' % (i, i, i, i) for i in "abcdefg")
BODY += '<div id=h>hhh <span>HHHHH</span></div>'
BODY += ''.join('<div id=%s>%s%s%s HHHHH</div>' % (i, i, i, i) for i in "mno")
BODY += '<div id=j>jjj ' + IMAGE + ' HHH</div>'
SELECT = 'getSelection().selectAllChildren(document.body);'
TABLE = BASE + RULES + BODY + '<script>' + SELECT + '</script>'

# 1. The table of rules, a row each.
data = render("table", TABLE)
ground("a ground", data, 0, GREEN)
check("a text", inked(data, 0, reddish) and not has(data, 0, DEFAULT))
ground("b ground", data, 1, WHITE)
check("b text", inked(data, 1, reddish) and not has(data, 1, DEFAULT))
ground("c ground", data, 2, BLUE)
ground("d ground", data, 3, WHITE)
check("d text", inked(data, 3, dark) and not has(data, 3, DEFAULT))
ground("e ground", data, 4, (127, 127, 255), 2)
ground("f default", data, 5, DEFAULT)
ground("g ground", data, 6, BLACK)
check("g text and shadow", inked(data, 6, light) and inked(data, 6, reddish))
ground("h ground", data, 7, GREEN)
check("h inherited span", inked(data, 7, bluish))
ground("m ground", data, 8, YELLOW)
check("m color over text-fill-color", inked(data, 8, magentaish) and not has(data, 8, (0, 170, 0), 30))
ground("n ground", data, 9, YELLOW)
check("n text", inked(data, 9, dark))
ground("o alpha", data, 10, (95, 231, 95), 2)
ground("j no rules", data, 11, DEFAULT)

# 2. What getComputedStyle reads back.
script = ("for(const e of document.querySelectorAll('div')){const s=getComputedStyle(e,'::selection');"
          "console.log('TT '+e.id+' '+s.backgroundColor+' '+s.color+' '+s.textDecorationLine+' '+s.fontSize)}"
          "const s=getComputedStyle(document.querySelector('#h span'),'::selection');"
          "console.log('TT hs '+s.backgroundColor+' '+s.color)")
path = write("computed", BASE + RULES + BODY + '<script>' + SELECT + script + '</script>')
out = subprocess.run([browser, "--run", "--settle-ms=300", path], cwd=work, capture_output=True,
                     timeout=120).stdout.decode("utf-8", "replace")
got = [line.strip() for line in out.splitlines() if line.startswith("TT ")]
none = "rgba(0, 0, 0, 0)"
want = ["TT a rgb(0, 255, 0) rgb(255, 0, 0) none 20px",
        "TT b %s rgb(255, 0, 0) none 20px" % none,
        "TT c rgb(0, 0, 255) rgb(0, 0, 0) none 20px",
        "TT d %s rgb(0, 0, 0) none 20px" % none,
        "TT e rgba(0, 0, 255, 0.5) rgb(0, 0, 0) none 20px",
        "TT f %s rgb(0, 0, 0) none 20px" % none,
        "TT g rgb(0, 0, 0) rgb(255, 255, 255) underline 20px",
        "TT h rgb(0, 255, 0) rgb(0, 0, 0) none 20px",
        "TT m rgb(255, 255, 0) rgb(255, 0, 255) none 20px",
        "TT n rgb(255, 255, 0) rgb(0, 0, 0) none 20px",
        "TT o rgba(0, 255, 0, 0.533) rgba(0, 0, 0, 0.533) none 20px",
        "TT j %s rgb(0, 0, 0) none 20px" % none,
        "TT hs rgb(0, 255, 0) rgb(0, 0, 255)"]
for one, expected in zip(got + [""] * len(want), want):
    check("computed %s" % expected.split()[1], one == expected, "%r" % (one,))

# 3. A selection taken away leaves the page as before it.
plain = render("plain", BASE + RULES + BODY)
data = render("cleared", TABLE + '<script>setTimeout(function(){getSelection().removeAllRanges()},100)</script>')
check("cleared", data == plain)

# 4. Rules a script adds paint in the next frame, over an element with a rule and over one without.
script = ("setTimeout(function(){var s=document.createElement('style');"
          "s.textContent='#a::selection{background:#00f}#f::selection{background:#f0f}';document.head.appendChild(s)},100)")
data = render("added", TABLE + '<script>' + script + '</script>')
ground("added over a rule", data, 0, BLUE)
ground("added where none", data, 5, MAGENTA)

# 5. Text a page keeps from being selected is not painted, but what is edited is.
GREEN_ALL = 'div::selection{background:#0f0}</style>'
data = render("unselectable", BASE + GREEN_ALL + '<div style="user-select:none">no HHHH</div><div>yes HHHH</div>'
              '<div contenteditable style="user-select:none">edit HHHH</div><script>' + SELECT + '</script>')
ground("user-select none", data, 0, WHITE)
ground("selectable", data, 1, GREEN)
ground("edited", data, 2, GREEN)

# 6. An iframe's selection, with its own rules.
inner = BASE + 'div::selection{background:#ff0}</style><div>frame HHHH</div><script>' + SELECT + '</script>'
frame = '<iframe style="display:block;border:0;width:300px;height:60px" srcdoc="%s"></iframe>' % html.escape(inner, quote=True)
data = render("frame", BASE + '</style>' + frame)
ground("iframe", data, 0, YELLOW)

# 7. The controls: an input's own rule, a rule of an element above, two lines of a textarea and a password's circles.
CONTROLS = BASE + '#i::selection{background:#ff0;color:#f0f}body::selection{background:#0f0}</style>'
data = render("input", CONTROLS + '<input id=i value="iii HHHHH"><textarea id=k>kkk HHHHH</textarea><div>qqq HHHHH</div>'
              '<script>i.focus();i.select()</script>')
check("input", has(data, 0, YELLOW) and inked(data, 0, magentaish) and not has(data, 0, DEFAULT))
ground("textarea not selected", data, 1, WHITE)

data = render("part", CONTROLS + '<input id=i value="iii HHHHH"><script>i.focus();i.setSelectionRange(4,6)</script>')
ground("input part before", data, 0, WHITE)
check("input part", has(data, 0, YELLOW) and inked(data, 0, magentaish) and inked(data, 0, dark))

data = render("lines", BASE + 'textarea::selection{background:#0f0;color:#f00}</style>'
              '<textarea id=k style="height:60px">kkk HHH\nlll HHH</textarea><script>k.focus();k.select()</script>')
check("textarea first line", has(data, 0, GREEN) and inked(data, 0, reddish) and not has(data, 0, DEFAULT))
check("textarea second line", has(data, 1, GREEN) and inked(data, 1, reddish) and not has(data, 1, DEFAULT))

data = render("password", BASE + 'input::selection{background:#0f0;color:#f00}</style>'
              '<input id=p type=password value="abcdef"><script>p.focus();p.select()</script>')
check("password", has(data, 0, GREEN) and inked(data, 0, reddish) and not has(data, 0, DEFAULT))

data = render("control-default", BASE + '</style><input id=i value="iii HHHHH"><script>i.focus();i.select()</script>')
check("input without rules", has(data, 0, DEFAULT))

if failed == 0:
    print("%s: PASS" % test_name)
    sys.exit(0)
print("%s: FAIL" % test_name)
sys.exit(1)
PY
