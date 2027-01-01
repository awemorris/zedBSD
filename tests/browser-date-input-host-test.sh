#!/bin/sh
# Checks on the Linux host the fields of date and time inputs: the box they take, the keys that type, step, empty and
# move between them, Tab among them, a press on one, the value and the input and change events that follow, the reset
# and a script's value, the fields in Japanese order, and the validity of a date filled in part.  The sizes are checked by what the indicator and two more
# digits of a year add, and the values by the calendar.
# Last line: browser-date-input-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-date-input-host-test.sh [WORK_DIR]
#   BROWSER_FONT=path/to/font.ttf names the font for a browser built without the fonts beside it.
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-date-input}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-date-input-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
font = os.environ.get("BROWSER_FONT")
failures = 0

def expect(what, got, wanted):
    global failures
    ok = got == wanted
    print(("ok: " if ok else "FAIL: ") + what + ("" if ok else " (got %r, expected %r)" % (got, wanted)))
    if not ok:
        failures += 1

# Runs a page and gives the lines its scripts logged after "> ".
def run(body, script, keys=None, language="en_US.UTF-8", click=None):
    with open(os.path.join(work, "page.html"), "w") as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body{margin:0}input{display:block}'
                  '.none::-webkit-calendar-picker-indicator{display:none}</style></head><body>%s<script>'
                  'function L(s){console.log("> "+s)}function $(i){return document.getElementById(i)}'
                  '["input","change"].forEach(function(t){document.addEventListener(t,function(v){'
                  'L(t+" "+v.target.id+" "+v.target.value)})});%s</script></body></html>' % (body, script))
    command = [browser, "--run", "--width=480", "--height=360"]
    if font:
        command.append("--font=" + font)
    if click:
        command.append("--click=" + click)
    if keys:
        command.append("--key=" + ",".join(keys))
    env = dict(os.environ, LANG=language, LC_ALL=language)
    result = subprocess.run(command + ["page.html"], cwd=work, env=env, capture_output=True, text=True,
                            errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return [line[2:] for line in result.stdout.splitlines() if line.startswith("> ")]

def events(lines):
    return [line for line in lines if line.startswith("input ") or line.startswith("change ")]

def values(lines, name):
    return [line[len(name) + 1:] for line in lines if line.startswith(name + " ")]

# A browser that finds no font lays nothing out: every size is 0 and nothing below would tell about the fields.
lines = run('<p id=p>text</p>', 'L("laid out "+($("p").getBoundingClientRect().height>0))')
if lines != ["laid out true"]:
    print("browser-date-input-host-test: FAIL (the browser lays nothing out; without fonts beside it, set BROWSER_FONT)")
    sys.exit(1)

# The box: the indicator takes 1em and 2px on each side, and a year of six digits is two digits wider than four.
lines = run('<input type=date id=a><input type=date id=b class=none><input type=date id=c max="2026-12-31">'
            '<span id=d style="font:13.3333px monospace">00</span>',
            'function w(i){return $(i).getBoundingClientRect().width}'
            'L("icon "+(w("a")-w("b")).toFixed(1));L("year "+(Math.abs(w("a")-w("c")-w("d"))<=1));'
            'L("tall "+($("a").getBoundingClientRect().height>=21.3))')
expect("the indicator's room, the year's and the height", lines, ["icon 17.3", "year true", "tall true"])

# Typing: the month, the day and then the year, whose digits name the years 0002, 0020, 0202 and 2026 in turn.
lines = run('<input type=date id=a>', '$("a").focus()', ["0", "1", "1", "5", "2", "0", "2", "6"])
wanted = []
for value in ["0002-01-15", "0020-01-15", "0202-01-15", "2026-01-15"]:
    wanted += ["input a " + value, "change a " + value]
expect("typed digits", events(lines), wanted)

# A 29th of February exists in 0020 and 2024 and not in 0002 or 0202; an empty value that stays empty says nothing.
lines = run('<input type=date id=a>', '$("a").focus()', ["0", "2", "2", "9", "2", "0", "2", "4"])
wanted = []
for value in ["0020-02-29", "", "2024-02-29"]:
    wanted += ["input a " + value, "change a " + value]
expect("a day that does not exist", events(lines), wanted)

# The arrows move and step, and Backspace empties a field.
lines = run('<input type=date id=a value="2026-01-15">', '$("a").focus()',
            ["ArrowUp", "ArrowRight", "ArrowDown", "ArrowRight", "ArrowUp", "Backspace"])
expect("arrows and Backspace", values(lines, "change a"), ["2026-02-15", "2026-02-14", "2027-02-14", ""])

# Tab goes through the fields and the indicator before it leaves; Shift+Tab comes back to the last field.
body = '<input type=date id=a value="2026-01-15"><input type=date id=b>'
watch = '$("a").focus();document.addEventListener("keyup",function(){L("at "+document.activeElement.id)})'
lines = run(body, watch, ["Tab", "ArrowUp"])
expect("Tab inside", values(lines, "change a") + values(lines, "at"), ["2026-01-16", "a", "a"])
lines = run(body, watch, ["Tab", "Tab", "Tab", "Tab"])
expect("Tab out after the indicator", values(lines, "at"), ["a", "a", "a", "b"])
lines = run(body, watch, ["Tab", "Tab", "Tab", "shift+Tab", "ArrowUp"])
expect("Shift+Tab back to the year", values(lines, "change a"), ["2027-01-15"])

# A press chooses the field under it: the day is after the month's two digits and the slash.
lines = run('<input type=date id=a value="2026-01-15">', 'document.addEventListener("click",function(){})', ["ArrowUp"],
            click="38,10")
expect("a press on the day", values(lines, "change a"), ["2026-01-16"])

# A 0 in the month names no date; Enter makes it 01 before it submits.
lines = run('<form id=f><input type=date id=a value="2026-03-15"><button>b</button></form>',
            '$("f").onsubmit=function(e){e.preventDefault();L("submit "+$("a").value)};$("a").focus()', ["0", "Enter"])
expect("Enter", [line for line in lines if not line.startswith("input ")], ["change a ", "change a 2026-01-15", "submit 2026-01-15"])

# A script's value and a reset refill the fields; a read-only input does not step; select() takes the focus.
lines = run('<input type=date id=a value="2026-01-15">',
            '$("a").focus();$("a").value="2024-03-01"', ["ArrowUp"])
expect("a script's value", values(lines, "change a"), ["2024-04-01"])
lines = run('<form id=f><input type=date id=a value="2026-01-15"></form>',
            '$("a").value="2024-03-01";$("a").focus();$("f").reset()', ["ArrowUp"])
expect("a reset", values(lines, "change a"), ["2026-02-15"])
lines = run('<input type=date id=a value="2026-01-15" readonly>', '$("a").focus()', ["ArrowUp", "0", "5", "Backspace"])
expect("read-only", events(lines), [])
lines = run('<input type=date id=a>', '$("a").select();L(document.activeElement.id)')
expect("select() focuses", lines, ["a"])

# In Japanese the year comes first (a year takes up to six digits, so the arrow leaves it).
lines = run('<input type=date id=a>', '$("a").focus()', list("2026") + ["ArrowRight"] + list("0115"), language="ja_JP.UTF-8")
expect("the Japanese order", values(lines, "change a")[-1:], ["2026-01-15"])

# A time with a meridiem: 2, 05 and p are 14:05.
lines = run('<input type=time id=a>', '$("a").focus()', ["0", "2", "0", "5", "p"])
expect("a time", values(lines, "change a")[-1:], ["14:05"])

# A date filled in part is bad input, and a required one missing too: it is not submitted, and :user-invalid waits.
watch = ('function V(){var v=$("a").validity;L("v "+v.badInput+" "+v.valueMissing+" "+$("a").matches(":invalid")+" "+'
         '$("a").matches(":user-invalid"))}document.addEventListener("keyup",V);$("a").focus()')
lines = run('<input type=date id=a required>', watch, ["1", "2"])
expect("a part of a date", values(lines, "v")[-1:], ["true true true false"])
lines = run('<input type=date id=a>', watch, ["0", "2", "3", "1"])
expect("a day past its month before the year", [events(lines), values(lines, "v")[-1:]], [[], ["true false true false"]])
lines = run('<input type=date id=a><input type=date id=b>', watch, ["1", "Tab", "Tab", "Tab"])
expect("a part left behind", values(lines, "v")[-1:], ["true false true false"])
lines = run('<input type=date id=a required>',
            '$("a").oninvalid=function(){L("invalid")};$("a").focus();document.addEventListener("keyup",function(){'
            'L("ok "+$("a").checkValidity()+" "+$("a").validationMessage)})', ["1"])
expect("the message of a part", lines,
       ["invalid", "ok false Please enter a valid value. The field is incomplete or has an invalid date."])

print("browser-date-input-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
