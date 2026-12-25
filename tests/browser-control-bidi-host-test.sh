#!/bin/sh
# Checks on the Linux host that a control's line is drawn in the order the bidirectional algorithm gives it: the
# placeholder of an empty <input>, the label of a button, a <select>'s chosen option and its list box rows, and
# that a one-line field places its line by the direction and text-align (the value included) and scrolls the right way.
# A control's picture is compared with the picture of a <div> of the same font, width, direction and characters
# (white-space: pre), which the page's own line layout orders.  A field's caret is the 1px wide rectangle of the display
# list, and a click is checked through the selection it makes.
# Last line: browser-control-bidi-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-bidi-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-bidi}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-control-bidi-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, re, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0
WIDTH, HEIGHT = 480, 140
# A box 460px wide stands at the right of a right-to-left page 480px wide, so it spans 20 to 480 there and 0 to 460
# on a left-to-right one.
BOX = {"ltr": (0, 460), "rtl": (20, 480)}
# The gray of a placeholder.
GRAY = "#757575"
# A control is made 90px tall below a margin, so that no letter of a fallback font is cut at its content box or the
# picture's edge.
STYLE = ('body{margin:0;padding-top:20px;background:#fff}'
         '.c{height:90px;width:460px;border:0;padding:0;margin:0;font-size:40px;font-family:sans-serif;line-height:normal;'
         'display:block;background:#fff;color:#000}'
         '.d{width:460px;margin:0;font-size:40px;font-family:sans-serif;line-height:normal;white-space:pre;color:#000}')

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

def references(text):
    return "".join("&#x%04X;" % ord(c) for c in text)

def page(name, direction, body, script=""):
    with open(os.path.join(work, name + ".html"), "w") as out:
        out.write('<!DOCTYPE html><html dir="%s"><head><meta charset="utf-8"><style>%s</style></head>'
                  '<body>%s<script>%s</script></body></html>' % (direction, STYLE, body, script))

def run(name, *args):
    result = subprocess.run([browser] + list(args) + ["--width=%d" % WIDTH, "--height=%d" % HEIGHT, name + ".html"],
                            cwd=work, capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d for %s: %s" % (result.returncode, name, result.stderr[-800:]))
    return result.stdout + result.stderr

def picture(name, direction, body):
    page(name, direction, body)
    path = os.path.join(work, name + ".ppm")
    run(name, "--render", "--output=" + path)
    if not os.path.exists(path):
        return b""
    with open(path, "rb") as data:
        return data.read().split(b"\n", 3)[3]

# The pixels that are not white, by their (column, row).
def inked(pixels):
    return {((at // 3) % WIDTH, (at // 3) // WIDTH): pixels[at:at + 3] for at in range(0, len(pixels), 3)
            if pixels[at:at + 3] != b"\xff\xff\xff"}

def columns(pixels):
    found = [column for column, row in inked(pixels)]
    return (min(found), max(found)) if found else (WIDTH, -1)

# The same pixels at the same columns, moved up or down alone: a <div>'s line box grows for a fallback font's
# letters, a control's line does not.
def same(control, written, what):
    drawn = inked(control)
    wanted = inked(written)
    moved = any(drawn == {(column, row + step): color for (column, row), color in wanted.items()}
                for step in range(-40, 41))
    check(len(drawn) > 50 and moved, "%s (columns %s, the <div>'s %s)" % (what, columns(control), columns(written)))

def field(value="", placeholder=None, kind="text", extra="", style=""):
    attributes = 'class="c" type="%s" value="%s" style="%s" %s' % (kind, references(value), style, extra)
    if placeholder is not None:
        attributes += ' placeholder="%s"' % references(placeholder)
    return '<input %s>' % attributes

def line(text, style="", extra=""):
    return '<div class="d" style="%s" %s>%s</div>' % (style, extra, references(text))

ARABIC = "\u0627\u0650\u0628\u0652\u062d\u064e\u062b\u0652 \u0641\u064a 2021 (wiki)!"
HEBREW = "\u05d0\u05d1\u05d2 123 (a)!"
MIXED = "ab \u05d0\u05d1\u05d2 cd"

# 1. A right-to-left page's placeholder shows as a <div> of the same characters, at the right of the box.
for name, text in (("arabic", ARABIC), ("hebrew", HEBREW), ("mixed", MIXED)):
    control = picture(name, "rtl", field(placeholder=text))
    written = picture(name + "-div", "rtl", line(text, "color:" + GRAY))
    same(control, written, "a right-to-left %s placeholder is drawn as the line of a <div>" % name)
    check(460 <= columns(control)[1] < 480, "the %s placeholder ends at the box's right (%s)" % (name, columns(control)))

# A left-to-right page's too.
control = picture("ltr", "ltr", field(placeholder=HEBREW))
written = picture("ltr-div", "ltr", line(HEBREW, "color:" + GRAY))
same(control, written, "a left-to-right field's Hebrew placeholder is drawn as the line of a <div>")

# 2. An empty dir=auto field takes no direction from its placeholder.
control = picture("auto", "rtl", field(placeholder=ARABIC, extra='dir="auto"'))
written = picture("auto-div", "rtl", line(ARABIC, "color:" + GRAY, 'dir="ltr"'))
same(control, written, "an empty dir=auto field's placeholder is drawn left to right, at the left")

# The caret of an empty field stands at the start of the direction, inside the box, not at the placeholder's.
def caret_x(name, direction, body, script):
    page(name, direction, body, 'var e=document.querySelector("input");e.focus();' + script)
    output = run(name, "--dump=paint")
    found = re.findall(r"^rect (-?[\d.]+) -?[\d.]+ 1\.00 [\d.]+ ", output, re.M)
    if not found:
        print("no caret is drawn for %s: %s" % (name, output[-500:]))
        return -1000.0
    return float(found[-1])

right = caret_x("caret-rtl", "rtl", field(placeholder=ARABIC), "")
left = caret_x("caret-ltr", "ltr", field(placeholder=ARABIC), "")
check(right == 479.0, "an empty right-to-left field's caret stands at the right (%s)" % right)
check(left == 0.0, "an empty left-to-right field's caret stands at the left (%s)" % left)

# 3. A button's label, a select's option and a list box's rows are in the order of the line.
for name, text in (("arabic", ARABIC), ("hebrew", HEBREW)):
    written = picture("button-" + name + "-div", "rtl", line(text, "text-align:center"))
    for kind in ("submit", "button"):
        control = picture(kind + "-" + name, "rtl", field(text, kind=kind))
        same(control, written, "a %s's %s label is drawn as the line of a centered <div>" % (kind, name))
    written = picture("select-" + name + "-div", "rtl", line(text, "text-align:left"))
    control = picture("select-" + name, "rtl",
                      '<select class="c" style="appearance:none"><option>%s</option></select>' % references(text))
    same(control, written, "a select's %s option is drawn as the line of a <div>" % name)
    written = picture("list-" + name + "-div", "rtl", line(text, "text-align:left;width:458px;padding-left:2px"))
    # The row has room above its letters for their marks: a list box cuts at its content box.
    control = picture("list-" + name, "rtl", '<select class="c" size="2" style="appearance:none">'
                      '<option style="padding-top:10px">%s</option></select>' % references(text))
    same(control, written, "a list box's %s row is drawn as the line of a <div>" % name)

# 4. A right-to-left field places its value by the direction and text-align.
for align in ("", "left", "right", "center", "end", "start"):
    style = "text-align:%s" % align if align else ""
    control = picture("value-" + (align or "none"), "rtl", field("abc", style=style))
    written = picture("value-" + (align or "none") + "-div", "rtl", line("abc", style))
    same(control, written, "a right-to-left field's value with text-align '%s' stands as a <div>'s" % align)
for align in ("right", "center", "end"):
    style = "text-align:" + align
    control = picture("ltr-value-" + align, "ltr", field("abc", style=style))
    written = picture("ltr-value-" + align + "-div", "ltr", line("abc", style))
    same(control, written, "a left-to-right field's value with text-align '%s' stands as a <div>'s" % align)

# 5. A long value: the caret stays in the box at either end, and a click where it stands picks it again.
def picked(name, direction, body, start, x):
    page(name, direction, body,
         'var e=document.querySelector("input");e.focus();e.setSelectionRange(%d,%d);'
         'document.addEventListener("click",function(){console.log("P "+e.selectionStart)})' % (start, start))
    output = run(name, "--run", "--click=%d,60" % x)
    found = re.search(r"P (\d+)", output)
    return int(found.group(1)) if found else None

LONG = "abcdefghij klmnopqrs tuvwxyz " * 2
for direction in ("ltr", "rtl"):
    for start in (0, len(LONG)):
        name = "long-%s-%d" % (direction, start)
        x = caret_x(name, direction, field(LONG), "e.setSelectionRange(%d,%d);" % (start, start))
        first, past = BOX[direction]
        check(first <= x <= past - 1, "a long %s value's caret at %d is in the box (%s)" % (direction, start, x))
        got = picked(name + "-click", direction, field(LONG), start, max(first, min(past - 1, int(round(x)))))
        check(got == start, "a click where a long %s value's caret stands picks %d (%s)" % (direction, start, got))

# A right-to-left field with a long value shows its end first: the caret at its end stands at the right.
x = caret_x("long-end", "rtl", field(LONG), "e.setSelectionRange(%d,%d);" % (len(LONG), len(LONG)))
check(x == 479.0, "a long right-to-left value's caret at its end stands at the right (%s)" % x)

# 6. A right-to-left password's bullets stand at the right.
control = picture("password", "rtl", field("abc", kind="password"))
written = picture("password-div", "rtl", line("\u2022\u2022\u2022"))
same(control, written, "a right-to-left password's bullets are drawn as a <div>'s")

# 7. A negative text-indent keeps a field's text out of sight: no scroll brings it back.
for direction in ("ltr", "rtl"):
    hidden = picture("indent-" + direction, direction, field(placeholder="Search", style="text-indent:-9999px") +
                     field("abc", style="text-indent:-9999px"))
    check(len(hidden) == WIDTH * HEIGHT * 3 and not inked(hidden),
          "a %s field with a negative text-indent shows no text (columns %s)" % (direction, columns(hidden)))

# The x the display list gives a field's "abc".
def text_x(name, direction, body, script):
    page(name, direction, body, script)
    output = run(name, "--dump=paint")
    found = re.findall(r'^text (-?[\d.]+) .*"abc"$', output, re.M)
    if len(found) != 1:
        print("no one text abc for %s: %s" % (name, output[-500:]))
        return -1000.0
    return float(found[0])

# A left-to-right field's text stands at the indent; a right-to-left one's indent is at its right, so a negative one
# moves the text that far right of where it stands without.
FOCUS = 'var e=document.querySelector("input");e.focus();'
for kind, value, placeholder in (("value", "abc", None), ("placeholder", "", "abc")):
    for state, script in (("", ""), (" focused", FOCUS)):
        for pixels in (-9999, -20):
            name = "indent-ltr%d-%s%s" % (pixels, kind, state.strip())
            x = text_x(name, "ltr", field(value, placeholder, style="text-indent:%dpx" % pixels), script)
            check(x == pixels, "a%s ltr field's %s with text-indent %dpx stays there (%s)" % (state, kind, pixels, x))
        name = "indent-rtl-%s%s" % (kind, state.strip())
        plain = text_x(name, "rtl", field(value, placeholder), script)
        moved = text_x(name + "-20", "rtl", field(value, placeholder, style="text-indent:-20px"), script)
        check(plain > 0 and moved == plain + 20,
              "a%s rtl field's %s with text-indent -20px stands 20px further right (%s, %s)" % (state, kind, plain, moved))

if failures == 0:
    print("browser-control-bidi-host-test: PASS")
else:
    print("browser-control-bidi-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
