#!/bin/sh
# Checks on the Linux host that a control's line is drawn in the order the bidirectional algorithm gives it: the
# placeholder of an empty <input>, the label of a button, a <select>'s chosen option and its list box rows, the values
# of an <input> and a <textarea> (row by row), and that a one-line field places its line by the direction and
# text-align and scrolls the right way.  A control's picture is compared with the picture of a <div> of the same font,
# width, direction and characters, which the page's own line layout orders.  A field's caret is the 1px wide rectangle
# of the display list, a click is checked through the selection it makes, and a selection's highlight through the
# rectangles of the display list.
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
# picture's edge.  A textarea has no resize grip, which a <div> does not draw.
STYLE = ('body{margin:0;padding-top:20px;background:#fff}'
         '.c{height:90px;width:460px;border:0;padding:0;margin:0;font-size:40px;font-family:sans-serif;line-height:normal;'
         'display:block;background:#fff;color:#000}'
         '.d{width:460px;margin:0;font-size:40px;font-family:sans-serif;line-height:normal;white-space:pre;color:#000}'
         '.t{width:460px;height:120px;border:0;padding:0;margin:0;font-size:24px;font-family:sans-serif;'
         'line-height:40px;display:block;background:#fff;color:#000;resize:none}'
         '.u{width:460px;margin:0;font-size:24px;font-family:sans-serif;line-height:40px;white-space:pre-wrap;'
         'overflow-wrap:break-word;color:#000}')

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
    page(name, direction, body, 'var e=document.querySelector("input");if(e)e.focus();' + script)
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

# An empty textarea's caret stands where an empty input's of the same style does, whatever the placeholder's width.
for direction, align in (("ltr", "left"), ("ltr", "right"), ("ltr", "center"), ("rtl", "start"), ("rtl", "left"), ("rtl", "center")):
    style = "text-align:%s;width:200px;padding:0;border:0" % align
    one = caret_x("empty-input-%s-%s" % (direction, align), direction, '<input placeholder="hello" style="%s">' % style, "")
    many = caret_x("empty-area-%s-%s" % (direction, align), direction, '<textarea placeholder="hello" style="%s"></textarea>' % style,
                   'document.querySelector("textarea").focus();')
    check(one == many, "an empty %s textarea's caret with text-align '%s' stands as an input's (%s, %s)" % (direction, align, many, one))

# 3. A button's label, a select's option and a list box's rows are in the order of the line.
for name, text in (("arabic", ARABIC), ("hebrew", HEBREW)):
    written = picture("button-" + name + "-div", "rtl", line(text, "text-align:center"))
    for kind in ("submit", "button"):
        control = picture(kind + "-" + name, "rtl", field(text, kind=kind))
        same(control, written, "a %s's %s label is drawn as the line of a centered <div>" % (kind, name))
    written = picture("select-" + name + "-div", "rtl", line(text))
    control = picture("select-" + name, "rtl",
                      '<select class="c" style="appearance:none"><option>%s</option></select>' % references(text))
    same(control, written, "a select's %s option is drawn as the line of a <div>" % name)
    written = picture("list-" + name + "-div", "rtl", line(text, "width:458px;padding-right:2px"))
    # The row has room above its letters for their marks: a list box cuts at its content box.
    control = picture("list-" + name, "rtl", '<select class="c" size="2" style="appearance:none;scrollbar-width:none">'
                      '<option style="padding-top:10px">%s</option></select>' % references(text))
    same(control, written, "a list box's %s row is drawn as the line of a <div>" % name)
    # A row takes the select's text-align, and its own direction and text-align.
    for align in ("left", "center"):
        written = picture("list-" + align + "-" + name + "-div", "rtl", line(text, "text-align:%s;width:456px;padding:0 2px" % align))
        control = picture("list-" + align + "-" + name, "ltr" if align == "left" else "rtl",
                          '<select class="c" size="2" style="appearance:none;scrollbar-width:none;margin-left:%dpx;text-align:%s">'
                          '<option dir="rtl" style="padding-top:10px">%s</option></select>' % (20 if align == "left" else 0, align, references(text)))
        same(control, written, "a list box's %s row with text-align '%s' is drawn as the line of a <div>" % (name, align))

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

# The end of a right-to-left field's value is at its left (even of Latin letters, whose run is at a higher level than
# the field): the caret there stands at the box's left, its start's caret at the right.
x = caret_x("long-end", "rtl", field(LONG), "e.setSelectionRange(%d,%d);" % (len(LONG), len(LONG)))
check(x == 20.0, "a long right-to-left value's caret at its end stands at the left (%s)" % x)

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

# 8. A field's value and a textarea's rows are drawn as the lines of a <div> of the same characters.
VALUES = (("hebrew", "\u05d0\u05d1\u05d2"), ("arabic", "\u0645\u0631\u062d\u0628\u0627 2021"), ("mixed", MIXED),
          ("digits", "\u05d0\u05d1\u05d2 123"), ("brackets", "(a)!"), ("marks", "\u0627\u0650\u0628\u0652\u062d\u064e\u062b\u0652"))
for direction in ("ltr", "rtl"):
    for name, text in VALUES:
        control = picture("field-%s-%s" % (direction, name), direction, field(text))
        written = picture("field-%s-%s-div" % (direction, name), direction, line(text))
        same(control, written, "a %s field's %s value is drawn as the line of a <div>" % (direction, name))

def area(text, style="", extra=""):
    return '<textarea class="t" style="%s" %s>%s</textarea>' % (style, extra, references(text))

def block(text, style="", extra=""):
    return '<div class="u" style="%s" %s>%s</div>' % (style, extra, references(text))

# Words too wide to share a row of the textarea, so that each wraps to a row of its own, with a space hanging past it.
WORDS = ("\u05d0\u05d1\u05d2\u05d3" * 6, "\u05d3\u05d2\u05d1\u05d0" * 6, "ab(\u05d0)cd" * 5)
WRAPPED = " ".join(WORDS)
EMPTY_ROW = "\u05d0\u05d1\u05d2 1\n\n(\u05d3) 2"
for direction in ("ltr", "rtl"):
    for name, text in (("wrapped", WRAPPED), ("empty row", EMPTY_ROW)):
        for align in ("", "center", "right"):
            key = "area-%s-%s-%s" % (direction, name[0], align or "none")
            style = "text-align:%s" % align if align else ""
            control = picture(key, direction, area(text, style))
            # The <div> takes the rows one by one: the space that wraps a row hangs past it and draws nothing.
            rows = WORDS if text == WRAPPED else (text,)
            written = picture(key + "-div", direction, "".join(block(row, style) for row in rows))
            same(control, written, "a %s textarea's %s rows with text-align '%s' are drawn as a <div>'s"
                 % (direction, name, align))

# Under dir=auto each paragraph of a textarea takes its own direction.
first, second = "abc \u05d0\u05d1\u05d2!", "\u05d0\u05d1\u05d2 abc!"
control = picture("area-auto", "ltr", area(first + "\n" + second, extra='dir="auto"'))
written = picture("area-auto-div", "ltr", block(first, extra='dir="auto"') + block(second, extra='dir="auto"'))
same(control, written, "a dir=auto textarea's paragraphs are drawn each in its own direction")

# An empty textarea's right-to-left placeholder.
control = picture("area-hint", "rtl", '<textarea class="t" placeholder="%s"></textarea>' % references(HEBREW))
written = picture("area-hint-div", "rtl", block(HEBREW, "color:" + GRAY))
same(control, written, "a textarea's right-to-left placeholder is drawn as a <div>'s")

# A textarea that does not wrap, with a row wider than its box, stands at the box's left, from where it scrolls.
page("area-pre", "rtl", area("\u05d0\u05d1\u05d2 " * 30, "white-space:pre"))
found = re.findall(r"^text (-?[\d.]+) ", run("area-pre", "--dump=paint"), re.M)
check(found == ["20.00"], "a wide row of a textarea that does not wrap stands at the box's left (%s)" % found)

# 9. The caret stands at the side the levels give it: the characters' places are a <div>'s ranges.
def places(name, direction, text):
    page(name, direction, line(text, extra='id="v"'),
         'var t=document.getElementById("v").firstChild,r=document.createRange();'
         'for(var i=0;i<t.length;i++){r.setStart(t,i);r.setEnd(t,i+1);var b=r.getBoundingClientRect();'
         'console.log("R "+i+" "+b.left+" "+b.right)}')
    return [(float(a), float(b)) for i, a, b in
            re.findall(r"R (\d+) (-?[\d.]+) (-?[\d.]+)", run(name, "--run"))]

def caret_at(name, direction, text, place):
    return caret_x(name, direction, field(text), "e.setSelectionRange(%d,%d);" % (place, place))

def near(a, b):
    return abs(a - b) <= 0.5

HEBREW4, BOTH, NUMBERED = "\u05d0\u05d1\u05d2\u05d3", "ab\u05d0\u05d1\u05d2cd", "\u05d0\u05d1\u05d2 123"
for direction, text, expected in (
        ("ltr", HEBREW4, lambda r: {0: min(a for a, b in r), 1: r[0][0], 4: max(b for a, b in r)}),
        ("ltr", BOTH, lambda r: {2: r[1][1], 5: r[5][0]}),
        ("rtl", NUMBERED, lambda r: {4: r[3][0], 7: min(a for a, b in r)})):
    name = "places-%s-%d" % (direction, len(text))
    rects = places(name + "-div", direction, text)
    if len(rects) != len(text):
        check(False, "no ranges for %s (%s)" % (name, rects))
        continue
    for place, x in sorted(expected(rects).items()):
        got = caret_at("%s-%d" % (name, place), direction, text, place)
        check(near(got, x), "a %s field's caret at %d of %s stands at %s (%s)" % (direction, place, name, x, got))

# 10. A click a pixel beside each caret picks its place; a click at either end of the box picks the line's end there.
def click_at(name, direction, text, x, kind="text"):
    page(name, direction, field(text, kind=kind),
         'var e=document.querySelector("input");e.focus();'
         'document.addEventListener("click",function(){console.log("P "+e.selectionStart)})')
    found = re.search(r"P (\d+)", run(name, "--run", "--click=%d,60" % x))
    return int(found.group(1)) if found else None

def round_trip(name, direction, text, kind="text"):
    first, past = BOX[direction]
    drawn = [caret_x("%s-%d" % (name, k), direction, field(text, kind=kind), "e.setSelectionRange(%d,%d);" % (k, k))
             for k in range(len(text) + 1)]
    bad = []
    for k, x in enumerate(drawn):
        if sum(1 for other in drawn if abs(other - x) < 3) > 1:
            continue
        for side in (-1, 1):
            column = max(first + 1, min(past - 2, int(round(x)) + side))
            got = click_at(name + "-click", direction, text, column, kind)
            if got != k:
                bad.append((k, column, got))
    check(not bad, "clicks beside the carets of %s pick their places (%s; carets %s)" % (name, bad, drawn))
    return drawn

round_trip("trip-ltr-hebrew", "ltr", HEBREW4)
round_trip("trip-ltr-both", "ltr", BOTH)
round_trip("trip-rtl-numbered", "rtl", NUMBERED)
round_trip("trip-rtl-both", "rtl", BOTH)
ends = [click_at("end-ltr", "ltr", HEBREW4, x) for x in (1, 458)]
check(ends == [0, 4], "clicks left and right of an ltr field's Hebrew pick 0 and 4 (%s)" % ends)

# 11. A selection is highlighted run by run, the touching runs as one; a selected line feed of a right-to-left row is
# a space at its left.
def highlights(name, direction, body, script):
    page(name, direction, body, 'var e=document.querySelector("input,textarea");e.focus();' + script)
    output = run(name, "--dump=paint")
    return [(float(x), float(w)) for x, w in
            re.findall(r"^rect (-?[\d.]+) -?[\d.]+ (-?[\d.]+) [\d.]+ #59338fff", output, re.M)]

for direction, count in (("rtl", 3), ("ltr", 1)):
    found = highlights("select-%s" % direction, direction, field(BOTH), "e.setSelectionRange(1,6);")
    check(len(found) == count, "a %s field's selection from 1 to 6 is %d rectangles (%s)" % (direction, count, found))

page("space", "ltr", '<div class="u"><span id="a">a b</span><br><span id="b">ab</span></div>',
     'function w(i){return document.getElementById(i).getBoundingClientRect().width}console.log("W "+(w("a")-w("b")))')
found = re.search(r"W ([\d.]+)", run("space", "--run"))
space = float(found.group(1)) if found else -100.0
body = area("\u05d0\u05d1\u05d2\n\u05d3\u05d4")
page("feed-caret", "rtl", body, 'var e=document.querySelector("textarea");e.focus();e.setSelectionRange(3,3);')
carets = re.findall(r"^rect (-?[\d.]+) -?[\d.]+ 1\.00 [\d.]+ ", run("feed-caret", "--dump=paint"), re.M)
end = float(carets[-1]) if carets else -1000.0
found = highlights("feed", "rtl", body, "e.setSelectionRange(0,4);")
check(len(found) == 1 and near(found[0][0], end - space) and near(found[0][0] + found[0][1], 480.0),
      "a right-to-left textarea's selected line feed is a space at the left (%s, end %s, space %s)" % (found, end, space))

# 12. A right-to-left password's bullets run from the right; dir=auto takes a field's direction from its value.
drawn = round_trip("trip-password", "rtl", "abcd", kind="password")
check(drawn[0] == 479.0 and all(a > b for a, b in zip(drawn, drawn[1:])),
      "a right-to-left password's carets run from the right (%s)" % drawn)
sides = []
for name, text in (("auto-latin", "abc"), ("auto-hebrew", HEBREW4)):
    page(name, "ltr", field(text, extra='dir="auto"'))
    found = re.findall(r"^text (-?[\d.]+) ", run(name, "--dump=paint"), re.M)
    sides.append(float(found[0]) if found else -1.0)
check(sides[0] == 0.0 and sides[1] > 300, "a dir=auto field stands by its value's direction (%s)" % sides)

# 13. A long right-to-left value: its start is at the right, its end at the left, and a click there picks them.
LONG_HEBREW = "\u05d0\u05d1\u05d2 " * 20
for start, x in ((0, 479.0), (len(LONG_HEBREW), 20.0)):
    got = caret_x("long-hebrew-%d" % start, "rtl", field(LONG_HEBREW), "e.setSelectionRange(%d,%d);" % (start, start))
    check(got == x, "a long Hebrew value's caret at %d stands at %s (%s)" % (start, x, got))
    got = picked("long-hebrew-click-%d" % start, "rtl", field(LONG_HEBREW), start, max(20, min(478, int(x))))
    check(got == start, "a click there picks %d (%s)" % (start, got))

if failures == 0:
    print("browser-control-bidi-host-test: PASS")
else:
    print("browser-control-bidi-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
