#!/bin/sh
# Checks on the Linux host that ::placeholder (and ::-webkit-input-placeholder) styles the hint an empty text field or
# textarea draws: its color, fill color, opacity, visibility, font, text-transform and text-align, while the value, the
# caret and a field no rule names keep the field's own.
# Last line: browser-placeholder-style-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-placeholder-style-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-placeholder-style}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-placeholder-style-host-test: FAIL (build)"; exit 1; }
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

def paint(css, body, script=""):
    with open(os.path.join(work, "page.html"), "w") as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body{margin:0}'
                  'input,textarea{border:0;padding:0;margin:0;width:200px;height:60px;font-size:20px;display:block;'
                  'font-family:sans-serif}%s</style></head><body>%s<script>var e=document.querySelector("input,textarea");'
                  '%s</script></body></html>' % (css, body, script))
    result = subprocess.run([browser, "--dump=paint", "--width=480", "--height=240", "page.html"], cwd=work,
                            capture_output=True, text=True, errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return result.stdout

def texts(css, body, script=""):
    # Each text item as (x, baseline, size, color, text).
    found = re.findall(r'^text (\S+) (\S+) (\S+)px .* (#\w{8}) "(.*)"$', paint(css, body, script), re.M)
    return [(float(x), float(y), float(size), color, text) for x, y, size, color, text in found]

def colors(css, body, script=""):
    return [item[3] for item in texts(css, body, script)]

FIELD = '<input placeholder="hint">'
AREA = '<textarea placeholder="hint"></textarea>'
RED = "::placeholder{color:#f00}"

for name, body in (("a field", FIELD), ("a password field", '<input type="password" placeholder="hint">'), ("a textarea", AREA)):
    check(colors(RED, body) == ["#ffff0000"], "%s takes the color" % name)
    check(colors("::-webkit-input-placeholder{color:#f00}", body) == ["#ffff0000"], "%s takes the webkit name's color" % name)
    check(colors("", body) == [GRAY], "%s with no rule is gray" % name)
    check(colors(".other::placeholder{color:#f00}", body) == [GRAY], "%s with a rule for another class is gray" % name)

check(colors("::placeholder{opacity:.5;color:#f00}", FIELD) == ["#80ff0000"], "opacity fades it")
check(colors("::placeholder{opacity:0}", FIELD) == ["#00757575"], "no opacity paints nothing")
check(colors("::placeholder{opacity:1;color:#9ca3af}", FIELD) == ["#ff9ca3af"], "a reset's opacity and color")
check(colors("::placeholder{visibility:hidden}", FIELD) in ([], ["#00000000"]), "a hidden one paints nothing")
check(colors("::placeholder{display:none}", FIELD) == [GRAY], "display:none still shows it")
check(colors("::placeholder{-webkit-text-fill-color:#0f0;color:#f00}", FIELD) == ["#ff00ff00"], "a fill color of its own")
check(colors("input{-webkit-text-fill-color:#00f}::placeholder{color:#f00}", FIELD) == ["#ff0000ff"],
      "the field's fill color is inherited")
check(colors("input{-webkit-text-fill-color:#00f}", FIELD) == ["#ff0000ff"], "with no rule it is inherited too")
check(colors("input{color:#00f}::placeholder{color:inherit}", FIELD) == ["#ff0000ff"], "color:inherit is the field's")
check(colors("input{color:#00f}textarea{color:#00f}::placeholder{color:currentcolor}", AREA) == ["#ff0000ff"],
      "currentcolor is the field's")
check(colors("input{color:#00f}::placeholder{color:#f00}", '<input value="text" placeholder="hint">') == ["#ff0000ff"],
      "a value keeps the field's color")
check(colors(RED, '<input type="checkbox" placeholder="hint">' + FIELD) == ["#ffff0000"], "other controls have none")

check([t[4] for t in texts("::placeholder{text-transform:uppercase}", FIELD)] == ["HINT"], "text-transform")
right = texts("::placeholder{text-align:right}", FIELD)
check(len(right) == 1 and right[0][0] > 100, "text-align (%s)" % right)

small = texts("::placeholder{font-size:10px}", FIELD)
value = texts("", '<input value="hint">')
check(len(small) == 1 and len(value) == 1 and small[0][2] == 10 and small[0][1] == value[0][1],
      "a smaller font stands on the value's baseline (%s, %s)" % (small, value))
bold = paint("::placeholder{font-weight:bold}", FIELD)
check(re.search(r'^text .* bold 1 #ff757575 "hint"$', bold, re.M) is not None, "font-weight")
mono = paint("::placeholder{font-family:monospace}", FIELD)
check(re.search(r'^text .* face 1 .*"hint"$', mono, re.M) is not None, "font-family")

# The caret is one wide; the dots of a textarea's resizing corner are not it.
def caret(css, body):
    bars = re.findall(r"^rect (\S+) (\S+) 1\.00 (\S+) .*$", paint(css, body, "e.focus();"), re.M)
    return [bar for bar in bars if bar[2] != "1.00"]

plain, smaller = caret("", FIELD), caret("::placeholder{font-size:10px}", FIELD)
check(len(plain) == 1 and plain == smaller, "the caret is as the field's (%s, %s)" % (plain, smaller))
plain, smaller = caret("", AREA), caret("::placeholder{font-size:10px}", AREA)
check(len(plain) == 1 and plain == smaller, "a textarea's caret is as the field's (%s, %s)" % (plain, smaller))

lines = texts("::placeholder{font-size:10px}", '<textarea placeholder="one&#10;two"></textarea>')
check(len(lines) == 2 and 0 < lines[1][1] - lines[0][1] < 16, "a textarea's lines are its placeholder's (%s)" % lines)

# Restyling after a first drawing.
def later(css, body, script):
    return colors(css, body, "e.offsetWidth;requestAnimationFrame(function(){%s});" % script)

check(later(".on::placeholder{color:#f00}", FIELD, 'e.className="on"') == ["#ffff0000"], "a class added restyles it")
check(later("::placeholder{color:#0f0}.on::placeholder{color:#f00}", FIELD, 'e.className="on"') == ["#ffff0000"],
      "a class over another rule restyles it")
FOCUS = "input::placeholder{color:#f00}input:focus::placeholder{opacity:0}"
check(later(FOCUS, FIELD, "e.focus();") == ["#00ff0000"], "focus hides it")
check(later(FOCUS, FIELD, "e.focus();requestAnimationFrame(function(){e.blur();});") == ["#ffff0000"], "blur shows it again")

if failures == 0:
    print("browser-placeholder-style-host-test: PASS")
else:
    print("browser-placeholder-style-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
