#!/bin/sh
# Checks on the Linux host that the selected text of an <input> or a <textarea> is highlighted: a rectangle of the
# page selection's translucent blue for each line, drawn in place of the caret.  The right places are read from the
# same page with the selection collapsed: the caret's place (the 1px by 40px rectangle of the display list), so no
# position is written into the test.  A line feed that is selected adds the width of a space (the difference between
# the widths of two spans).  Nothing is highlighted without the focus, in a disabled field, over a placeholder, for
# an empty selection or over a field of no opacity.
# Last line: browser-control-selection-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-selection-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-selection}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-control-selection-host-test: FAIL (build)"; exit 1; }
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

def field(text, attributes='style="width:460px"'):
    return '<input %s value="%s">' % (attributes, references(text))

def area(text, attributes='style="width:440px;height:200px"'):
    return '<textarea %s>%s</textarea>' % (attributes, references(text))

def run(body, script, *args):
    with open(os.path.join(work, "page.html"), "w") as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body{margin:0}'
                  'input,textarea,button,p,span{border:0;padding:0;margin:0;font-size:40px;font-family:sans-serif}'
                  'input,textarea,p{display:block}</style></head><body>%s'
                  '<script>var e = document.querySelector("input,textarea");%s</script></body></html>'
                  % (body, script))
    result = subprocess.run([browser] + list(args) + ["--width=480", "--height=240", "page.html"], cwd=work,
                            capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return result.stdout + result.stderr

# The highlights and the carets (x, y, width, height) of the page after a script.
def painted(body, script):
    output = run(body, script, "--dump=paint")
    rects = [(float(r[0]), float(r[1]), float(r[2]), float(r[3]), r[4])
             for r in re.findall(r"^rect (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) (-?[\d.]+) (#[0-9a-f]{8})", output, re.M)]
    highlights = [r[:4] for r in rects if r[4] == "#59338fff"]
    carets = [r[:4] for r in rects if r[2] == 1.0 and r[3] == 40.0]
    return highlights, carets

def selecting(start, end, direction="none"):
    return 'e.focus();e.setSelectionRange(%d,%d,"%s");' % (start, end, direction)

# Where the caret stands in a text (or a control's own place) when the selection is collapsed there.
def caret(body, place):
    carets = painted(body, selecting(place, place))[1]
    if not carets:
        print("no caret is drawn at %d" % place)
        return (-1000.0, -1000.0)
    return (carets[-1][0], carets[-1][1])

def near(a, b):
    return abs(a - b) <= 0.1

def box(rect, left, right, top, height=40.0):
    return near(rect[0], left) and near(rect[0] + rect[2], right) and near(rect[1], top) and near(rect[3], height)

def show(rects):
    return " ".join("(%g %g %g %g)" % r for r in rects) or "none"

# The width a space takes, as the difference of two spans.
def space_width():
    output = run('<span id="a">a b</span><br><span id="b">ab</span>',
                 'function w(i){return document.getElementById(i).getBoundingClientRect().width}'
                 'console.log("W "+(w("a")-w("b")))', "--run")
    found = re.search(r"W ([\d.]+)", output)
    return float(found.group(1)) if found else -1.0

space = space_width()
check(space > 1, "a space has a width (%s)" % space)

# 1. A field's selection, forward and backward.
body = field("Hello world")
two, eight = caret(body, 2), caret(body, 8)
for direction in ("forward", "backward"):
    highlights, carets = painted(body, selecting(2, 8, direction))
    check(len(highlights) == 1 and box(highlights[0], two[0], eight[0], two[1]) and not carets,
          "a %s selection is highlighted from 2 to 8 and has no caret (%s, carets %d)"
          % (direction, show(highlights), len(carets)))

# 2. The same as the highlight of a paragraph's selection.
field_rects = painted(body, selecting(2, 8))[0]
paragraph = painted('<p>Hello world</p>', 'var t=document.querySelector("p").firstChild,r=document.createRange();'
                    'r.setStart(t,2);r.setEnd(t,8);getSelection().removeAllRanges();getSelection().addRange(r);')[0]
check(len(field_rects) == 1 and len(paragraph) == 1 and all(near(a, b) for a, b in zip(field_rects[0], paragraph[0])),
      "a field's highlight is a paragraph's (%s, %s)" % (show(field_rects), show(paragraph)))

# 3. A textarea's lines, an empty one among them: "ab cd", "", "ef", "gh" selected from 1 to 8.
body = area("ab cd\n\nef\ngh")
one, five, six, seven, eight = [caret(body, k) for k in (1, 5, 6, 7, 8)]
highlights, carets = painted(body, selecting(1, 8))
check(len(highlights) == 3 and box(highlights[0], one[0], five[0] + space, one[1])
      and box(highlights[1], 0.0, space, six[1]) and box(highlights[2], seven[0], eight[0], seven[1]) and not carets,
      "a selection over an empty line is highlighted line by line (%s)" % show(highlights))

# 4. The last, empty line of a text that ends in a line feed is not highlighted.
body = area("ab\n")
zero, two = caret(body, 0), caret(body, 2)
highlights = painted(body, selecting(0, 3))[0]
check(len(highlights) == 1 and box(highlights[0], zero[0], two[0] + space, zero[1]),
      "a line feed at the end adds a space and no line (%s)" % show(highlights))

# 5. A wrapped line.
body = area("the quick brown fox", 'style="width:200px;height:200px"')
start, finish = caret(body, 2), caret(body, 17)
highlights = painted(body, selecting(2, 17))[0]
check(len(highlights) == 2 and near(highlights[0][0], start[0]) and near(highlights[0][1], start[1])
      and highlights[0][0] + highlights[0][2] <= 200.1 and box(highlights[1], 0.0, finish[0], finish[1]),
      "a wrapped selection is highlighted on both lines (%s)" % show(highlights))

# 6. Arabic letters, placed by their drawn forms (they run from the right, the field from the left).
BEH, INITIAL, MEDIAL, FINAL = "\u0628", "\ufe91", "\ufe92", "\ufe90"
forms = field(INITIAL + MEDIAL * 6 + FINAL)
two, five = caret(forms, 2), caret(forms, 5)
highlights = painted(field(BEH * 8), selecting(2, 5))[0]
check(len(highlights) == 1 and box(highlights[0], five[0], two[0], two[1]),
      "Arabic letters are highlighted where they are drawn (%s)" % show(highlights))
narrow = 'style="width:100px;height:200px"'
forms = area(INITIAL + MEDIAL * 8 + FINAL, narrow)
five, six, nine, ten = caret(forms, 5), caret(forms, 6), caret(forms, 9), caret(forms, 10)
highlights = painted(area(BEH * 10, narrow), selecting(5, 9))[0]
check(len(highlights) == 2 and box(highlights[0], five[0] - 2 * (five[0] - six[0]), five[0], five[1])
      and box(highlights[1], nine[0], ten[0], nine[1]),
      "Arabic letters on two lines are highlighted where they are drawn (%s)" % show(highlights))

# 7. A password, a read-only field, and a long one in padding.
body = field("abcdef", 'type="password" style="width:460px"')
two, four = caret(body, 2), caret(body, 4)
highlights = painted(body, selecting(2, 4))[0]
check(len(highlights) == 1 and box(highlights[0], two[0], four[0], two[1]),
      "a password is highlighted over its bullets (%s)" % show(highlights))
plain = field("Hello")
one, three = caret(plain, 1), caret(plain, 3)
highlights = painted(field("Hello", 'readonly style="width:460px"'), selecting(1, 3))[0]
check(len(highlights) == 1 and box(highlights[0], one[0], three[0], one[1]),
      "a read-only field's selection is highlighted (%s)" % show(highlights))
highlights = painted(field("abcdefghijklmnopqrstuvwxyz", 'style="width:200px;padding:20px"'), selecting(0, 26))[0]
check(len(highlights) == 1 and highlights[0][0] >= 19.9 and highlights[0][0] + highlights[0][2] <= 220.1,
      "a long field's highlight stays in its content box (%s)" % show(highlights))

# 8. A scrolled textarea.
body = area("aaaa\nbbbb\ncccc\ndddd\neeee", 'style="width:440px;height:100px"')
highlights = painted(body, 'e.focus();e.setSelectionRange(0,24);e.scrollTop=50;')[0]
check(2 <= len(highlights) < 5 and all(r[1] >= -0.1 and r[1] + r[3] <= 100.1 for r in highlights),
      "a scrolled textarea highlights the lines it shows, inside its box (%s)" % show(highlights))

# 9. Nothing to highlight.
body = field("Hello world")
for name, script in (("without the focus", 'e.setSelectionRange(2,5);'),
                     ("after blur", selecting(2, 5) + 'e.blur();'),
                     ("in an empty selection", selecting(2, 2))):
    highlights = painted(body, script)[0]
    check(not highlights, "no highlight %s (%s)" % (name, show(highlights)))
highlights = painted(field("Hello world") + field("other"),
                     selecting(2, 5) + 'document.querySelectorAll("input")[1].focus();')[0]
check(not highlights, "no highlight when another field has the focus (%s)" % show(highlights))
highlights = painted(field("Hello", 'disabled style="width:460px"'), 'e.focus();e.setSelectionRange(1,3);')[0]
check(not highlights, "no highlight in a disabled field (%s)" % show(highlights))
highlights, carets = painted('<input style="width:460px" placeholder="hint">', 'e.focus();e.select();')
check(not highlights and len(carets) == 1, "a placeholder selected has a caret and no highlight (%s)" % show(highlights))

# 10. A field in an iframe, and one of no opacity.
INNER = ('<style>body{margin:0}input{border:0;padding:0;font-size:40px;font-family:sans-serif}</style>'
         '<input value=Hello><script>var e=document.querySelector(\'input\');e.focus();e.setSelectionRange(1,3)</script>')
frame = '<iframe style="border:0;width:300px;height:100px" srcdoc="%s"></iframe>' % INNER.replace('"', "&quot;")
highlights = painted(frame, '')[0]
check(len(highlights) == 1, "a field in an iframe is highlighted (%s)" % show(highlights))
highlights = painted(field("Hello", 'style="width:460px;opacity:0"'), selecting(1, 3))[0]
check(not highlights, "no highlight over a field of no opacity (%s)" % show(highlights))

if failures == 0:
    print("browser-control-selection-host-test: PASS")
else:
    print("browser-control-selection-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
