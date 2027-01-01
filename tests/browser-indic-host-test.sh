#!/bin/sh
# Checks on the Linux host that the browser draws the vowel signs of Indic scripts in their order, and Arabic
# letters in the forms their neighbours give them.  Arabic text is compared with the page that writes the
# presentation forms themselves (joined by hand from the Unicode charts).  A syllable
# is compared, byte for byte, with the page that writes its glyphs in the order drawn, each in a span of its own so
# that nothing there is reordered; the same for a canvas's fillText.  A box too narrow for two syllables breaks
# between them, a Range over a sign drawn on both sides of its consonant is as wide as the three glyphs, emphasis
# marks one per cluster, and a textarea, a paragraph and a canvas of many such syllables are drawn (the count of
# glyphs passes the count of characters).  An array too short for them is found only by a browser built with
# AddressSanitizer (its arena gives each piece exactly its size): name it in BROWSER.
# Last line: browser-indic-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-indic-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-indic}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-indic-host-test: FAIL (build)"; exit 1; }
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

def spans(text):
    return "".join("<span>%s</span>" % references(c) for c in text)

def page(name, body, script=""):
    with open(os.path.join(work, name + ".html"), "w") as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"></head>'
                  '<body style="margin:0;background:#fff;color:#000;font-size:40px">%s<script>%s</script></body></html>'
                  % (body, script))

def run(name, *args):
    result = subprocess.run([browser] + list(args) + [name + ".html"], cwd=work, capture_output=True, text=True,
                            errors="replace", timeout=120)
    if result.returncode != 0:
        print("the browser exits %d for %s: %s" % (result.returncode, name, result.stderr[-800:]))
        return None
    return result.stdout + result.stderr

def picture(name, body, script="", height=80):
    page(name, body, script)
    path = os.path.join(work, name + ".ppm")
    if run(name, "--render", "--output=" + path, "--width=480", "--height=%d" % height) is None:
        return None
    with open(path, "rb") as data:
        return data.read()

# The pixels of a picture that are not white.
def ink(ppm):
    if ppm is None:
        return 0
    pixels = ppm.split(b"\n", 3)[3]
    return sum(1 for at in range(0, len(pixels), 3) if pixels[at:at + 3] != b"\xff\xff\xff")

# The columns of the pixels where two pictures 480 wide differ (white alone when other is None).
def different(ppm, other):
    pixels = ppm.split(b"\n", 3)[3]
    base = b"\xff" * len(pixels) if other is None else other.split(b"\n", 3)[3]
    return [(at // 3) % 480 for at in range(0, len(pixels), 3) if pixels[at:at + 3] != base[at:at + 3]]

# The first and last of them.
def columns(ppm, other):
    found = different(ppm, other)
    return (min(found), max(found)) if found else (480, -1)

# A syllable, and its glyphs in the order drawn.
ORDERS = [
    ("ki", "\u0995\u09bf", "\u09bf\u0995"),
    ("ko", "\u0995\u09cb", "\u09c7\u0995\u09be"),
    ("kau", "\u0995\u09cc", "\u09c7\u0995\u09d7"),
    ("dda-nukta-i", "\u09a1\u09bc\u09bf", "\u09bf\u09a1\u09bc"),
    ("kssa-i", "\u0995\u09cd\u09b7\u09bf", "\u0995\u09cd\u09bf\u09b7"),
    ("deva-ki", "\u0915\u093f", "\u093f\u0915"),
    ("deva-qa-i", "\u0915\u093c\u093f", "\u093f\u0915\u093c"),
    ("hindi", "\u0939\u093f\u0928\u094d\u0926\u0940", "\u093f\u0939\u0928\u094d\u0926\u0940"),
    ("sentence", "\u09a4\u09cb\u09ae\u09be\u0995\u09c7 \u09a6\u09c7\u0996\u09bf",
     "\u09c7\u09a4\u09be\u09ae\u09be\u09c7\u0995 \u09c7\u09a6\u09bf\u0996"),
]

# The other scripts of India and Sri Lanka: a sign before, one on both sides, and one drawn as four glyphs.
ORDERS += [
    ("guru-ki", "\u0a15\u0a3f", "\u0a3f\u0a15"),
    ("guru-sha-i", "\u0a38\u0a3c\u0a3f", "\u0a3f\u0a38\u0a3c"),
    ("gujr-ki", "\u0a95\u0abf", "\u0abf\u0a95"),
    ("orya-ke", "\u0b15\u0b47", "\u0b47\u0b15"),
    ("orya-ko", "\u0b15\u0b4b", "\u0b47\u0b15\u0b3e"),
    ("taml-kai", "\u0b95\u0bc8", "\u0bc8\u0b95"),
    ("taml-ko", "\u0b95\u0bca", "\u0bc6\u0b95\u0bbe"),
    ("taml-kau", "\u0b95\u0bcc", "\u0bc6\u0b95\u0bd7"),
    ("mlym-ke", "\u0d15\u0d46", "\u0d46\u0d15"),
    ("mlym-ko", "\u0d15\u0d4b", "\u0d47\u0d15\u0d3e"),
    ("sinh-ke", "\u0d9a\u0dd9", "\u0dd9\u0d9a"),
    ("sinh-koo", "\u0d9a\u0ddd", "\u0dd9\u0d9a\u0dcf\u0dca"),
]

# The pictures mean something: the text is drawn, and not as the boxes of a character no font has.
first = picture("probe", "<div>%s</div>" % references("\u0995\u09bf"))
box = picture("probe-box", "<div>%s</div>" % references("\u1780\u1780"))
check(ink(first) > 100 and first != box, "the Bengali text is drawn from a font")

for name, written, drawn in ORDERS:
    text = picture(name, "<div>%s</div>" % references(written))
    order = picture(name + "-order", "<div>%s</div>" % spans(drawn).replace("<span>&#x0020;</span>", " "))
    check(text is not None and ink(text) > 100 and text == order, "%s is drawn in its order" % name)
    unordered = picture(name + "-unordered", "<div>%s</div>" % spans(written).replace("<span>&#x0020;</span>", " "))
    check(unordered is not None and unordered != order, "%s as written is another picture" % name)

# Arabic text, and the presentation forms its letters take.
FORMS = [
    ("beh-yeh-teh", "\u0628\u064a\u062a", "\ufe91\ufef4\ufe96"),
    ("lam-alef", "\u0644\u0627", "\ufefb"),
    ("beh-lam-alef", "\u0628\u0644\u0627", "\ufe91\ufefc"),
    ("zwnj", "\u0645\u06cc\u200c\u062e\u0648\u0627\u0647\u0645",
     "\ufee3\ufbfd\u200c\ufea7\ufeee\ufe8d\ufeeb\ufee2"),
    ("marked", "\u0628\u064e\u064a\u062a", "\ufe91\u064e\ufef4\ufe96"),
    ("persian", "\u067e\u0686\u06af\u06a9", "\ufb58\ufb7d\ufb95\ufb8f"),
]
for name, written, forms in FORMS:
    text = picture(name, "<div>%s</div>" % references(written))
    order = picture(name + "-forms", "<div>%s</div>" % references(forms))
    check(text is not None and ink(text) > 100 and text == order, "%s is drawn in its forms" % name)
# A vowel mark stands over its letter, not beside it.
bare = picture("bare", "<div>%s</div>" % references("\u0628"))
with_mark = picture("with-mark", "<div>%s</div>" % references("\u0628\u064e"))
if bare is None or with_mark is None:
    check(False, "the letter and its mark are drawn")
else:
    letter, mark = columns(bare, None), columns(with_mark, bare)
    check(letter[0] <= mark[0] <= mark[1] <= letter[1], "the mark %s stands over its letter %s" % (mark, letter))
isolated = picture("isolated", "<div>%s</div>" % references("\ufe8f\ufef1\ufe95"))
check(isolated is not None and isolated != picture("joined", "<div>%s</div>" % references("\ufe91\ufef4\ufe96")),
      "the isolated forms are another picture than the joined ones")

# A canvas draws and measures the same way.
CANVAS = '<canvas id="c" width="400" height="70"></canvas>'
DRAW = ('var x = document.getElementById("c").getContext("2d"); x.font = "40px sans-serif"; x.fillStyle = "#000";'
        'x.fillText("%s", 10, 50);')
# The kerning of two characters written one after the other is not that of a syllable's parts, so there is none here.
DRAW_APART = DRAW.replace("x.fillStyle", 'x.fontKerning = "none"; x.fillStyle')
for name, written, drawn in ORDERS[1:3] + ORDERS[-1:]:
    text = picture("canvas-" + name, CANVAS, DRAW_APART % written)
    order = picture("canvas-" + name + "-order", CANVAS, DRAW_APART % drawn)
    check(text is not None and ink(text) > 100 and text == order, "canvas %s is drawn in its order" % name)

# A box too narrow for two syllables has one on each line.
NARROW = '<div style="width:1px;word-break:break-all">%s</div>'
ko = references("\u0995\u09cb")
text = picture("narrow", NARROW % (ko * 3), height=240)
order = picture("narrow-order", NARROW % "<br>".join([ko] * 3), height=240)
one = picture("narrow-one", "<div>%s</div>" % (ko * 3), height=240)
check(text is not None and text == order and text != one, "a narrow box breaks between the syllables")

# A Range over the syllable is as wide as its three glyphs, and the text's and the canvas's measures agree.
page("widths", '<div><span id="o">%s</span></div><div><span id="a">&#x09C7;</span></div><div><span id="b">&#x0995;</span></div>'
     '<div><span id="c">&#x09BE;</span></div>' % ko,
     'function w(id) { return document.getElementById(id).getBoundingClientRect().width; }'
     'var r = document.createRange(); r.selectNodeContents(document.getElementById("o"));'
     'var x = document.createElement("canvas").getContext("2d"); x.font = "40px sans-serif";'
     'console.log("W " + r.getBoundingClientRect().width + " " + w("o") + " " + (w("a") + w("b") + w("c")) + " "'
     ' + x.measureText("\\u0995\\u09cb").width);')
output = run("widths", "--run", "--width=480", "--height=200") or ""
found = re.search(r"W ([\d.]+) ([\d.]+) ([\d.]+) ([\d.]+)", output)
if found is None:
    check(False, "the widths are read: " + output[-500:])
else:
    in_range, element, sum_of, canvas = [float(value) for value in found.groups()]
    print("widths: range %s element %s glyphs %s canvas %s" % (in_range, element, sum_of, canvas))
    check(sum_of > 10 and abs(in_range - sum_of) <= 1.0 / 64 and abs(element - sum_of) <= 1.0 / 64,
          "a sign on both sides is as wide as its two parts")
    check(abs(canvas - sum_of) <= 1.0 / 64 * 3, "the canvas measures it the same")

# Many of them, whose glyphs are half as many again as their characters: a textarea, a paragraph and a canvas.
many = picture("many", '<textarea style="width:440px;height:200px;font-size:20px">%s</textarea>' % (ko * 500), height=240)
check(many is not None and ink(many) > 1000, "a textarea of 500 syllables is drawn")
line = picture("many-line", '<p style="font-size:20px">%s</p>' % (ko * 500))
check(line is not None and ink(line) > 500, "a paragraph of 500 syllables is drawn")
drawn = picture("many-canvas", CANVAS, DRAW % ("\\u0995\\u09cb" * 500))
check(drawn is not None and ink(drawn) > 500, "a canvas's 500 syllables are drawn")

koo = references("\u0d9a\u0ddd")
many = picture("many-sinhala", '<textarea style="width:440px;height:200px;font-size:20px">%s</textarea>' % (koo * 500), height=240)
check(many is not None and ink(many) > 1000, "a textarea of 500 syllables of four glyphs is drawn")
drawn = picture("many-sinhala-canvas", CANVAS, DRAW % ("\\u0d9a\\u0ddd" * 500))
check(drawn is not None and ink(drawn) > 500, "a canvas's 500 syllables of four glyphs are drawn")

# Emphasis marks: one for each cluster, also where a sign is drawn first (KA, KA virama SSA I has two).
MARKED = '<div style="font-size:40px;line-height:3;text-emphasis-style:filled dot">%s</div>'
word = references("\u0995\u0995\u09cd\u09b7\u09bf")
marked = picture("emphasis", MARKED % word, height=140)
plain = picture("emphasis-plain", '<div style="font-size:40px;line-height:3">%s</div>' % word, height=140)
if marked is None or plain is None:
    check(False, "the emphasis pictures are drawn")
else:
    marks = sorted(set(column for column in different(marked, plain)))
    runs = sum(1 for at, column in enumerate(marks) if at == 0 or column != marks[at - 1] + 1)
    check(runs == 2, "two emphasis marks for two clusters (%d)" % runs)

# Text with a letter spacing keeps the syllable together.
spaced = picture("spaced", '<div style="letter-spacing:8px">%s</div>' % (ko * 2))
apart = picture("spaced-order", '<div>%s<span style="margin-left:8px">%s</span><span style="margin-left:8px"></span></div>'
                % (ko, ko))
check(spaced is not None and spaced == apart, "a letter spacing follows the syllable, not its parts")

# An Arabic word cut at a line's end is drawn, measured and picked in the forms the lines were broken by: ten BEH in
# a right-to-left box 100px wide, an initial and then medial forms (FE91, FE92) on the first line, medial and then
# final on the second.
CUT = '<p dir="rtl" style="margin:0;width:100px;overflow-wrap:anywhere;font-family:sans-serif">%s</p>'
beh = references("\u0628" * 10)
cut = picture("cut", CUT % beh, height=200)
lines = references("\ufe91" + "\ufe92" * 6) + "<br>" + references("\ufe92\ufe92\ufe90")
written = picture("cut-forms", CUT % lines, height=200)
# The written forms stay in the box but for a pixel of their own ink past their advance.
check(cut is not None and ink(cut) > 100 and cut == written and columns(cut, None)[1] <= 101,
      "the cut word %s is drawn in its forms, in its box" % (columns(cut, None) if cut is not None else None,))
CARET = ('var p = document.querySelector("p"), t = p.firstChild, r = document.createRange();'
         'var x = document.createElement("canvas").getContext("2d"); x.font = "40px sans-serif";'
         'var a = x.measureText("\\uFE91").width, b = x.measureText("\\uFE92").width;'
         'var n = 1; while (n < 8 && a + n * b <= 100) n++;'
         'r.setStart(t, n - 1); r.setEnd(t, n); var q = r.getBoundingClientRect();'
         'r.setStart(t, n); r.setEnd(t, n + 1); var s = r.getBoundingClientRect();'
         'console.log("C " + n + " " + a + " " + b + " " + q.left + " " + q.width + " " + s.left + " " + s.width);'
         'document.addEventListener("click", function () { console.log("P " + getSelection().anchorOffset); });')
page("caret", CUT % beh, CARET)
output = run("caret", "--run", "--width=480", "--height=200") or ""
found = re.search(r"C (\d+) ([\d.]+) ([\d.]+) (-?[\d.]+) ([\d.]+) (-?[\d.]+) ([\d.]+)", output)
if found is None:
    check(False, "the caret's widths are read: " + output[-500:])
else:
    n, a, b, left, width, next_left, next_width = int(found.group(1)), *[float(value) for value in found.groups()[1:]]
    print("cut word: %d letters on the first line, forms %s %s, last letter at %s, %s wide; the next line's first at %s,"
          " %s wide" % (n, a, b, left, width, next_left, next_width))
    check(abs(left - (100 - a - (n - 1) * b)) <= 0.1 and abs(width - b) <= 0.1,
          "the last letter of the first line stands where its medial form is drawn")
    check(abs(next_left - (100 - b)) <= 0.1 and abs(next_width - b) <= 0.1,
          "the first letter of the second line stands where its medial form is drawn")
    # Three quarters into that letter from its right: past its middle, so the point is after it (offset n).
    click = "%d,20" % round(100 - a - (n - 2) * b - 0.75 * b)
    output = run("caret", "--run", "--click=" + click, "--width=480", "--height=200") or ""
    picked = re.search(r"P (\d+)", output)
    check(picked is not None and int(picked.group(1)) == n,
          "a click past the last letter's middle picks the place after it (%s, expected %d)"
          % (picked.group(1) if picked else None, n))

if failures == 0:
    print("browser-indic-host-test: PASS")
else:
    print("browser-indic-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
