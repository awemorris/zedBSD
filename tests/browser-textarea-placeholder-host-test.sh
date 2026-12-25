#!/bin/sh
# Checks on the Linux host that an empty <textarea> draws its placeholder: the lines of the display list are those of
# a textarea whose value is the same text in the placeholder's gray (wrapped, broken at line feeds, padded, scrolled
# and clipped alike), the caret stays at the start, and neither the value, the selection nor the scroll size has it.
# Last line: browser-textarea-placeholder-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-textarea-placeholder-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-textarea-placeholder}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-textarea-placeholder-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, re, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0
GRAY = "#ff757575"

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

def references(text):
    return "".join("&#x%X;" % ord(c) for c in text)

def run(body, script, *args):
    with open(os.path.join(work, "page.html"), "w") as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body{margin:0}'
                  'textarea{border:0;padding:0;margin:0;width:200px;height:120px;font-size:20px;display:block;'
                  'font-family:sans-serif}</style></head><body>%s<script>var e=document.querySelector("textarea");'
                  '%s</script></body></html>' % (body, script))
    result = subprocess.run([browser] + list(args) + ["--width=480", "--height=240", "page.html"], cwd=work,
                            capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return result.stdout + result.stderr

def items(body, script=""):
    return re.findall(r"^(?:text|clip|unclip)\b.*$", run(body, script, "--dump=paint"), re.M)

def texts(found):
    return re.findall(r'^text .*"(.*)"$', "\n".join(found), re.M)

def hinted(text, style="", extra=""):
    return '<textarea placeholder="%s" style="%s" %s></textarea>' % (references(text), style, extra)

def valued(text, style="", extra=""):
    # A line feed at the start of the element's text is dropped by the parser, so one more goes before it.
    return '<textarea style="%s;color:#757575" %s>&#10;%s</textarea>' % (style, extra, references(text))

LONG = "The quick brown fox jumps over the lazy dog and goes on"
for name, text, style, extra, lines in (
        ("a short", "hint", "", "", 1),
        ("a long", LONG, "", "", 3),
        ("a broken", "one\ntwo\n\nfour", "", "", 3),
        ("a padded", LONG, "padding:7px 11px", "", 3),
        ("an unwrapped", LONG, "", 'wrap="off"', 1),
        ("a white-space: pre", LONG, "white-space:pre", "", 1),
        ("a transformed", "hint", "text-transform:uppercase", "", 1),
        ("a right-to-left", "\u05d0\u05d1\u05d2 123", "", 'dir="rtl"', 1)):
    a, b = items(hinted(text, style, extra)), items(valued(text, style, extra))
    check(a == b and len(texts(a)) >= lines and all(GRAY in line for line in a if line.startswith("text")),
          "%s placeholder is drawn as the value is (%s, %s)" % (name, texts(a), texts(b)))

check(texts(items(hinted("a\r\nb\rc\n\r\nd"))) == ["a", "b", "c", "d"], "carriage returns end lines")
a, b = items(hinted("a\r\nb\rc\n\r\nd")), items(hinted("a\nb\nc\n\nd"))
check(a == b, "a carriage return and a line feed are one line's end")

# The style's color is the value's, not the placeholder's (as in a one-line field).
a = items(hinted("hint", "color:#ff0000"))
check(len(a) > 0 and texts(a) == ["hint"] and GRAY in "".join(a), "a colored textarea's placeholder is gray (%s)" % a)
a = items('<textarea placeholder="hint" style="color:#ff0000">text</textarea>')
check(texts(a) == ["text"] and "#ffff0000" in "".join(a), "a value hides the placeholder (%s)" % a)

# Scripts: another placeholder, a value set and emptied, and the attribute taken away, each after a first drawing.
def later(body, script):
    return texts(items(body, "e.offsetWidth;requestAnimationFrame(function(){%s});" % script))
check(later(hinted("old"), 'e.placeholder="new"') == ["new"], "a changed placeholder is drawn")
check(later(hinted("old"), 'e.value="v"') == ["v"], "a value set hides it")
check(later(hinted("old"), 'e.value="v";e.value=""') == ["old"], "a value emptied shows it")
check(later(hinted("old"), 'e.removeAttribute("placeholder")') == [], "a removed placeholder is not drawn")

# The caret and the selection of an empty textarea do not see the placeholder.
def rectangles(body):
    return re.findall(r"^rect .*$", run(body, "e.focus();e.select();", "--dump=paint"), re.M)
a, b = rectangles(hinted("one\ntwo " + LONG)), rectangles("<textarea></textarea>")
check(a == b and len(a) > 0, "the caret stays at the start with nothing highlighted (%s)" % a)

# Nor do the value and the scroll size.
def sizes(body):
    found = re.search(r"S (.*)", run(body, 'console.log("S "+[e.value.length,e.textLength,e.scrollWidth,e.scrollHeight,'
                                           'e.selectionEnd])', "--run"))
    return found.group(1) if found else None
a, b = sizes(hinted(LONG * 4)), sizes("<textarea></textarea>")
check(a == b and a is not None, "the value and the scroll size are an empty textarea's (%s, %s)" % (a, b))

if failures == 0:
    print("browser-textarea-placeholder-host-test: PASS")
else:
    print("browser-textarea-placeholder-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
