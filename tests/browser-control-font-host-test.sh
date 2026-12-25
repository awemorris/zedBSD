#!/bin/sh
# Checks on the Linux host that the text of a form control is picked, drawn and measured in the page's web font, as
# the page's other text is: an <input>, a <textarea>, a button, a <select> and a list box are drawn in the face of a
# <p> of the same font-family; the caret, a click and the wrapped lines of a textarea agree with what is drawn; a
# field's line is as high as a paragraph's; and a web font that cannot be read leaves the text in the default face.
# The web font is the tree's JetBrains Mono, whose "i" is far wider than the default face's, so no width is written
# into the test: the right places are read from the display list of the same page.
# Last line: browser-control-font-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-font-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-font}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-control-font-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
cp "$root/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf" "$work/web.ttf" || exit 1

"$python" -I - "$work" "$browser" <<'PY'
import os, re, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

def run(body, script, *args, source="web.ttf"):
    with open(os.path.join(work, "page.html"), "w") as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>@font-face{font-family:W;src:url(%s)}'
                  'body{margin:0}input,textarea,button,select,p{display:block;border:0;padding:0;margin:0;'
                  'font:40px W,sans-serif}p.d{font-family:sans-serif}</style></head><body>%s'
                  '<script>var e = document.querySelector("input,textarea");%s</script></body></html>'
                  % (source, body, script))
    result = subprocess.run([browser] + list(args) + ["--width=480", "--height=600", "page.html"], cwd=work,
                            capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return result.stdout + result.stderr

# The face of each text item of the display list, by the text it draws.
def faces(body, source="web.ttf"):
    output = run(body, "", "--dump=paint", source=source)
    return dict((text, int(face)) for face, text in
                re.findall(r'^text .* face (\d+) .*"(.*)"$', output, re.M))

# Where the caret stands (x, y) at a place, and the text lines drawn.
def caret(body, place):
    output = run(body, 'e.focus();e.setSelectionRange(%d,%d)' % (place, place), "--dump=paint")
    rects = re.findall(r"^rect (-?[\d.]+) (-?[\d.]+) 1\.00 (\d\d+\.\d\d) ", output, re.M)
    texts = re.findall(r'^text .*"(.*)"$', output, re.M)
    if not rects:
        print("no caret is drawn: " + output[-500:])
        return (-1000.0, -1000.0, 0.0, texts)
    return (float(rects[-1][0]), float(rects[-1][1]), float(rects[-1][2]), texts)

# The place a click at a point picks (None when no click is seen).
def click(body, x, y):
    output = run(body, 'document.addEventListener("click",function(){console.log("P "+e.selectionStart)})',
                 "--run", "--click=%d,%d" % (x, y))
    picked = re.search(r"P (\d+)", output)
    return int(picked.group(1)) if picked else None

# Clicks 2px to each side of the drawn caret places; returns those that pick another place.
def misses(body, places, drawn):
    bad = []
    for k in places:
        x, y, height, texts = drawn[k]
        for side in (-2, 2):
            picked = click(body, int(round(x)) + side, int(y + height / 2))
            if picked != k:
                bad.append((k, side, picked))
    return bad

# 1. Every control draws its text in the face of a paragraph of the same font-family.
controls = (('<input value="inin">', "inin", "an input"), ('<textarea rows=2>tata</textarea>', "tata", "a textarea"),
            ('<input type=submit value="susu">', "susu", "a submit button"), ('<button>bubu</button>', "bubu", "a button"),
            ('<select><option>sese</option></select>', "sese", "a select"),
            ('<select size=3><option>lili</option></select>', "lili", "a list box"),
            ('<input placeholder="phph">', "phph", "an input's placeholder"),
            ('<textarea rows=2 placeholder="tptp"></textarea>', "tptp", "a textarea's placeholder"))
found = faces('<p>wpwp</p><p class=d>dpdp</p>' + "".join(body for body, text, what in controls))
web, default = found.get("wpwp"), found.get("dpdp")
check(web is not None and default is not None and web != default,
      "the web font has a face of its own (%s, default %s)" % (web, default))
for body, text, what in controls:
    check(found.get(text) == web, "%s is drawn in the paragraph's face (%s, paragraph %s)" % (what, found.get(text), web))

# 2. A click 2px to either side of a drawn caret place picks it, in a field and on a textarea's second line.
body = '<input style="width:460px" value="iiiiiiii">'
drawn = [caret(body, k) for k in range(9)]
bad = misses(body, range(1, 8), drawn)
check(not bad and drawn[8][0] > 150, "clicks beside a field's drawn places pick them (%s, width %s)" % (bad, drawn[8][0]))

body = '<textarea style="width:130px;height:300px">iiiiiiiiii</textarea>'
drawn = [caret(body, k) for k in range(11)]
lines = drawn[0][3]
check(lines == ["iiiii", "iiiii"], "a textarea's text wraps in the web font (%s)" % lines)
bad = misses(body, range(6, 10), drawn)
check(not bad and drawn[6][1] > drawn[1][1], "clicks beside a second line's drawn places pick them (%s)" % bad)

# 3. A field's line is a paragraph's: a textarea of 3 rows is as high as 3 lines, an input as 1.
output = run('<p id=three>a<br>a<br>a</p><p id=one>a</p><textarea rows=3>a</textarea><input value="a">',
             'var t=document.querySelector("textarea"),i=document.querySelector("input");'
             'function h(id){return document.getElementById(id).getBoundingClientRect().height}'
             'onload=function(){setTimeout(function(){console.log("H "+t.clientHeight+" "+h("three")+" "+'
             'i.getBoundingClientRect().height+" "+h("one"))},100)}', "--run", "--async")
heights = re.search(r"H ([\d.]+) ([\d.]+) ([\d.]+) ([\d.]+)", output)
values = [float(value) for value in heights.groups()] if heights else [0.0, -10.0, 0.0, -10.0]
check(abs(values[0] - values[1]) < 1.0, "a textarea of 3 rows is as high as 3 lines (%s, %s)" % (values[0], values[1]))
check(abs(values[2] - values[3]) < 1.0, "an input is as high as a line (%s, %s)" % (values[2], values[3]))

# 4. A web font that cannot be read leaves the controls' text shown, in the default face.
found = faces('<p class=d>dpdp</p><input value="inin"><textarea rows=2>tata</textarea><button>bubu</button>', "none.ttf")
default = found.get("dpdp")
check(default is not None and all(found.get(text) == default for text in ("inin", "tata", "bubu")),
      "an unreadable web font leaves the text in the default face (%s)" % found)

if failures == 0:
    print("browser-control-font-host-test: PASS")
else:
    print("browser-control-font-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
