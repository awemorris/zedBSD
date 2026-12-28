#!/bin/sh
# Checks on the Linux host that the text a form control draws (a field's value, a password's bullets, a textarea's
# lines, a button's label, a select's option and a list box's rows) takes -webkit-text-fill-color, while a select's
# arrow and the caret keep the color, and that a control without one draws in its color.
# Last line: browser-control-fill-color-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-fill-color-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-fill-color}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-control-fill-color-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, re, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0
RED, BLUE, GREEN = "#ffff0000", "#ff0000ff", "#ff008000"

def check(got, want, what):
    global failures
    print("%s: %s%s" % ("ok" if got == want else "FAIL", what, "" if got == want else " (%s, not %s)" % (got, want)))
    if got != want:
        failures += 1

def paint(css, body, script=""):
    with open(os.path.join(work, "page.html"), "w") as out:
        out.write('<!DOCTYPE html><meta charset="utf-8"><style>input,textarea,select{color:#f00}%s</style>%s<script>'
                  'var e=document.body.firstElementChild;%s</script>' % (css, body, script))
    result = subprocess.run([browser, "--dump=paint", "--width=480", "--height=240", "page.html"], cwd=work,
                            capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return result.stdout

def texts(*page):
    return re.findall(r'^text .* (#\w{8}) "[^"]*"$', paint(*page), re.M)

FILL = "input,textarea,select{-webkit-text-fill-color:#00f}"
for name, body, count in (
        ("a field", '<input value="text">', 1),
        ("a password field", '<input type="password" value="text">', 1),
        ("a textarea", "<textarea>one&#10;two</textarea>", 2),
        ("a button", '<input type="button" value="text">', 1),
        ("a select", "<select><option>text</select>", 1),
        ("a list box", "<select size=3><option>one<option>two</select>", 2)):
    check(texts(FILL, body), [BLUE] * count, name + " takes the fill color")
    check(texts("", body), [RED] * count, name + " with none has its color")
check(texts("body{-webkit-text-fill-color:#008000}", '<input value="text">'), [GREEN], "the fill color is inherited")
check(texts(FILL, '<input value="text">', "e.offsetWidth;requestAnimationFrame(function(){e.style.webkitTextFillColor='green'})"),
      [GREEN], "a change is drawn")

# What is not text keeps the color.
arrow = re.findall(r"^rect .* (#\w{8})\b", paint(FILL, "<select><option>text</select>"), re.M)
check((RED in arrow, BLUE in arrow), (True, False), "the arrow keeps the color")
caret = re.findall(r"^rect \S+ \S+ 1\.00 \S+ (#\w{8})\b", paint(FILL + "input{border:0}", '<input value="text">', "e.focus()"), re.M)
check(caret, [RED], "the caret keeps the color")

if failures == 0:
    print("browser-control-fill-color-host-test: PASS")
else:
    print("browser-control-fill-color-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
