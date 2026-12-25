#!/bin/sh
# Checks on the Linux host that the caret and a click in an <input> or a <textarea> stand where the letters are
# drawn, for Arabic text whose letters take their forms from their neighbours.  Each page is compared with the page
# that writes the presentation forms themselves (joined by hand from the Unicode charts), which needs no
# neighbours: the drawn text, the caret's place (the last 1px by 40px rectangle of the display list), the ends of a
# selection's highlight (which is drawn in place of the caret), the place a click picks and a textarea's scroll
# width.  A lam and alef are one glyph, and a caret between them stands at its middle.
# Last line: browser-control-caret-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-caret-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-caret}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-control-caret-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, re, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

def references(text):
    return "".join("&#x%04X;" % ord(c) for c in text)

def field(text):
    return '<input style="width:460px" value="%s">' % references(text)

def area(text):
    return '<textarea style="width:100px;height:200px">%s</textarea>' % references(text)

def run(body, script, *args):
    with open(os.path.join(work, "page.html"), "w") as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body{margin:0}'
                  'input,textarea{border:0;padding:0;margin:0;font-size:40px;display:block;font-family:sans-serif}'
                  '</style></head><body>%s<script>var e = document.querySelector("input,textarea");%s</script>'
                  '</body></html>' % (body, script))
    result = subprocess.run([browser] + list(args) + ["--width=480", "--height=240", "page.html"], cwd=work,
                            capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return result.stdout + result.stderr

# Where the caret stands (x, y) at a place, and the text lines drawn.
def caret(body, place):
    output = run(body, 'e.focus();e.setSelectionRange(%d,%d)' % (place, place), "--dump=paint")
    rects = re.findall(r"^rect (-?[\d.]+) (-?[\d.]+) 1\.00 40\.00 ", output, re.M)
    texts = re.findall(r'^text .*"(.*)"$', output, re.M)
    if not rects:
        print("no caret is drawn: " + output[-500:])
        return (-1000.0, -1000.0, texts)
    return (float(rects[-1][0]), float(rects[-1][1]), texts)

# The place a click at a point picks (None when no click is seen).
def click(body, x, y):
    output = run(body, 'document.addEventListener("click",function(){console.log("P "+e.selectionStart)})',
                 "--run", "--click=%d,%d" % (x, y))
    picked = re.search(r"P (\d+)", output)
    return int(picked.group(1)) if picked else None

def scroll_width(body):
    output = run(body, 'console.log("S "+e.scrollWidth)', "--run")
    found = re.search(r"S (\d+)", output)
    return int(found.group(1)) if found else None

def near(a, b):
    return abs(a - b) <= 0.1

BEH, INITIAL, MEDIAL, FINAL = "\u0628", "\ufe91", "\ufe92", "\ufe90"

# Eight BEH in a field: an initial, six medial and a final form.
letters, forms = field(BEH * 8), field(INITIAL + MEDIAL * 6 + FINAL)
drawn = [caret(forms, k) for k in range(9)]
bad = []
for k in range(9):
    a = caret(letters, k)
    if not (near(a[0], drawn[k][0]) and a[2] == drawn[k][2] and a[2]):
        bad.append(k)
check(not bad, "a field's caret stands at each drawn boundary (differ at %s)" % bad)

# A selection is highlighted from one drawn boundary to the other (the letters run from the right).
output = run(letters, 'e.focus();e.setSelectionRange(2,5)', "--dump=paint")
spans = [(float(x), float(x) + float(w))
         for x, w in re.findall(r"^rect (-?[\d.]+) -?[\d.]+ (-?[\d.]+) 40\.00 #59338fff", output, re.M)]
check(len(spans) == 1 and near(spans[0][0], drawn[5][0]) and near(spans[0][1], drawn[2][0]),
      "a selection's highlight ends at the drawn boundaries (%s, drawn %s %s)" % (spans, drawn[2][0], drawn[5][0]))

# A click at a drawn boundary picks it.
bad = []
for k in range(9):
    picked = click(letters, int(round(drawn[k][0])), 20)
    if picked != k:
        bad.append((k, picked))
check(not bad, "a click at a field's drawn boundary picks it (wrong: %s)" % bad)

# Ten BEH in a textarea 100px wide: an initial and six medial forms, then two medial and a final form.
first_line, second_line = INITIAL + MEDIAL * 6, MEDIAL * 2 + FINAL
letters, forms = area(BEH * 10), area(INITIAL + MEDIAL * 8 + FINAL)
bad = []
wrong_text = []
for k in range(11):
    a, w = caret(letters, k), caret(forms, k)
    if not (near(a[0], w[0]) and near(a[1], w[1])):
        bad.append(k)
    if not (a[2] == w[2] == [first_line, second_line]):
        wrong_text.append(k)
check(not bad, "a textarea's caret stands at each drawn boundary (differ at %s)" % bad)
check(not wrong_text, "a textarea's lines are drawn in the forms of the whole word (differ at %s)" % wrong_text)

# A click on the second line: at the drawn places of 8 and 9, at the right half of its rightmost letter (the line's
# end, the field running left to right) and at the left half of its leftmost one (the line's start, 7).
places = [int(round(caret(forms, k)[0])) for k in (8, 9, 10)]
picked = [click(letters, x, 60) for x in (places[0], places[1], places[2] - 1, 1)]
check(picked == [8, 9, 10, 7], "a click on a textarea's second line picks 8, 9, 10 and 7 (%s)" % picked)

# The lines are no wider than the room.
widths = (scroll_width(letters), scroll_width(forms))
check(widths == (100, 100), "a textarea's scroll width is its own (%s %s)" % widths)

# BEH LAM ALEF BEH: a lam and alef are one glyph, its middle a caret's place between them.
letters, forms = field("\u0628\u0644\u0627\u0628"), field(INITIAL + "\ufefc\ufe8f")
w = [caret(forms, k) for k in range(4)]
a = [caret(letters, k) for k in range(5)]
check(near(a[0][0], w[0][0]) and near(a[1][0], w[1][0]) and near(a[3][0], w[2][0]) and near(a[4][0], w[3][0])
      and a[4][2] == w[3][2] and a[4][2],
      "a caret around a lam and alef stands at their glyph's sides (%s, drawn %s)"
      % ([value[0] for value in a], [value[0] for value in w]))
check(near(a[2][0], (w[1][0] + w[2][0]) / 2), "a caret between a lam and alef stands at their middle (%s)" % a[2][0])
picked = [click(letters, int(round(a[k][0])), 20) for k in (1, 2, 3)]
check(picked == [1, 2, 3], "a click around a lam and alef picks 1, 2, 3 (%s)" % picked)

# A vowel mark between the letters.
letters, forms = field("\u0628\u064e\u064a\u062a"), field("\ufe91\u064e\ufef4\ufe96")
bad = []
for k in (2, 3, 4):
    if not near(caret(letters, k)[0], caret(forms, k)[0]):
        bad.append(k)
check(not bad, "a caret after a vowel mark stands where the letters are drawn (differ at %s)" % bad)

# The pages mean something: the forms are drawn from a font and are not the isolated letter's width.
single = caret(field(BEH), 1)[0]
first = drawn[8][0] - drawn[1][0]
check(drawn[8][0] > 100 and abs(first - single) > 1,
      "the written forms have their own widths (%s wide, first %s, isolated %s)" % (drawn[8][0], first, single))

if failures == 0:
    print("browser-control-caret-host-test: PASS")
else:
    print("browser-control-caret-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
