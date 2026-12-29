#!/bin/sh
# Checks on the Linux host the calendar of date and time inputs: Alt+Down, Space,
# a press on the indicator and a finger's tap open it; the keys move the value
# with input and hear nothing in the page; Enter, a press and today choose, with
# change; Escape puts the value back; min, max and step are kept; a press
# outside closes; the pointer looks through months and years without changing
# the value; the value, its events and showPicker()'s errors are checked, and
# that the calendar is drawn.  The coordinates are those of an input at the top
# left corner, 200px by 24px, and the calendar below it.
# Last line: browser-date-picker-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-date-picker-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-date-picker}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-date-picker-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import datetime, os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

def expect(what, got, wanted):
    global failures
    ok = got == wanted
    print(("ok: " if ok else "FAIL: ") + what + ("" if ok else " (got %r, expected %r)" % (got, wanted)))
    if not ok:
        failures += 1

HEAD = ('<!DOCTYPE html><html><head><meta charset="utf-8"><style>body{margin:0;background:#fff}'
        'input{display:block;width:200px;height:24px}'
        '.whole{position:relative}.whole::-webkit-calendar-picker-indicator{opacity:0;position:absolute;'
        'left:0;top:0;right:0;bottom:0;width:auto;height:auto}</style></head><body>')

def page(body, script, name="page.html"):
    with open(os.path.join(work, name), "w") as out:
        out.write(HEAD + '%s<script>function L(s){console.log("> "+s)}function $(i){return document.getElementById(i)}'
                  '["input","change"].forEach(function(t){document.addEventListener(t,function(v){'
                  'L(t+" "+v.target.value)})});document.addEventListener("keydown",function(e){L("keydown "+e.key)});'
                  'document.addEventListener("submit",function(e){e.preventDefault();L("submit")});%s</script></body></html>'
                  % (body, script))

# Runs a page with keys and then steps and gives the lines its scripts logged after "> ".
def run(body, script="", keys=None, steps=None, language="en_US.UTF-8", output=None, height=600):
    page(body, script)
    command = [browser, "--run", "--width=480", "--height=%d" % height, "--settle-ms=200"]
    if keys:
        command.append("--key=" + ",".join(keys))
    if steps:
        command.append("--steps=" + ";".join(steps))
    if output:
        command.append("--output=" + output)
    env = dict(os.environ, LANG=language, LC_ALL=language)
    result = subprocess.run(command + ["page.html"], cwd=work, env=env, capture_output=True, text=True,
                            errors="replace", timeout=90)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    return [line[2:] for line in result.stdout.splitlines() if line.startswith("> ")]

# A finger's tap, as a program tells it: down, up, then the tap.
def finger(contact, x, y):
    return "touch:%d,%d,%d,down;touch:%d,%d,%d,up;tap:%d,%d,%d" % ((contact, x, y) * 3)

def events(lines):
    return [line for line in lines if line.startswith("input") or line.startswith("change")]

def keys_heard(lines):
    return [line[8:] for line in lines if line.startswith("keydown ")]

# Counts the pixels of a colour in a PPM written by --output.
def pixels(path, rgb):
    with open(path, "rb") as source:
        data = source.read()
    at = 0
    fields = []
    while len(fields) < 4:
        while data[at:at + 1].isspace():
            at += 1
        end = at
        while not data[end:end + 1].isspace():
            end += 1
        fields.append(data[at:end])
        at = end
    body = data[at + 1:]
    return sum(1 for i in range(0, len(body) - 2, 3) if body[i:i + 3] == bytes(rgb))

def date(value="", extra="", kind="date"):
    return '<form id=f><input type=%s id=a value="%s" %s></form>' % (kind, value, extra)

FOCUS = '$("a").focus()'

# The keys: the page hears only the one that opens it, and Enter chooses without submitting.
lines = run(date("2026-12-31"), FOCUS, ["alt+ArrowDown", "ArrowRight", "ArrowRight", "Enter"])
expect("Alt+Down, right, right, Enter", events(lines), ["input 2027-01-01", "input 2027-01-02", "change 2027-01-02"])
expect("the page's keys", keys_heard(lines), ["ArrowDown"])
lines = run(date("2026-12-31"), FOCUS, ["alt+ArrowDown", "ArrowRight", "Escape"])
expect("Escape puts it back", events(lines), ["input 2027-01-01", "input 2026-12-31"])

today = datetime.date.today()
lines = run(date(), FOCUS, ["Space", "Enter"])
expect("an empty date takes today", lines, ["keydown  ", "input %s" % today, "change %s" % today])

lines = run(date("2026-05-20", 'min=2026-05-10 max=2026-05-20'), FOCUS, ["alt+ArrowDown", "ArrowRight"], ["click:171,205"])
expect("past the max", events(lines), [])
lines = run(date("2026-05-07", "step=7"), FOCUS, ["alt+ArrowDown", "ArrowRight", "Enter"])
expect("a step of seven days", events(lines), ["input 2026-05-14", "change 2026-05-14"])

# Page Down keeps the day, Home and End go to the month's ends, Tab goes round to Clear.
lines = run(date("2026-01-31"), FOCUS, ["alt+ArrowDown", "PageDown", "Home", "End", "Enter"])
expect("Page Down, Home and End", events(lines),
       ["input 2026-02-28", "input 2026-02-01", "input 2026-02-28", "change 2026-02-28"])
lines = run(date("2026-05-10"), FOCUS, ["alt+ArrowDown", "Tab", "Enter"])
expect("Tab to Clear", events(lines), ["input ", "change "])

# The mouse: the indicator opens it, a day chooses it, the arrows only look, a press outside closes it.
lines = run(date("2026-05-10"), "", steps=["click:190,12", "click:207,173"])
expect("a press on the indicator and a day", events(lines), ["input 2026-05-15", "change 2026-05-15"])
lines = run(date("2026-05-10"), "", steps=["click:190,12", "click:245,51", "click:245,51", "click:400,400"])
expect("looking through months", events(lines), [])
lines = run(date("2026-05-10"), "", steps=["click:190,12", "click:135,51", "click:25,51", "click:25,51",
                                           "click:103,267", "click:166,105", "click:135,141"])
expect("a birth date in seven presses", events(lines), ["input 1990-03-07", "change 1990-03-07"])
lines = run(date("2026-05-10", "required"), "", steps=["click:190,12", "click:59,303"])
expect("Clear", events(lines), ["input ", "change "])
lines = run(date("2026-05-10"), "", steps=["click:40,12", "click:207,173"])
expect("a press on the fields only chooses a field", events(lines), [])
lines = run(date("2026-05-10", "readonly"), "", steps=["click:190,12", "click:207,173"])
expect("read-only opens nothing", events(lines), [])
lines = run(date("2026-05-10", "class=whole"), "", steps=["click:40,12", "click:207,173"])
expect("an indicator over the whole box", events(lines), ["input 2026-05-15", "change 2026-05-15"])
lines = run(date("2026-05-10"), "", steps=["click:190,12", "wheel:100,150,100", "click:207,173"])
expect("the wheel turns a month", events(lines), ["input 2026-06-19", "change 2026-06-19"])

# The other types, by the keys.
lines = run(date("2026-05-10T10:00", kind="datetime-local"), FOCUS, ["alt+ArrowDown", "ArrowRight", "Enter"])
expect("a date and a time", events(lines), ["input 2026-05-11T10:00", "change 2026-05-11T10:00"])
lines = run(date("2026-05", kind="month"), FOCUS, ["alt+ArrowDown", "ArrowRight", "Enter"])
expect("a month", events(lines), ["input 2026-06", "change 2026-06"])
lines = run(date("2026-W20", kind="week"), FOCUS, ["alt+ArrowDown", "ArrowDown", "Enter"])
expect("a week", events(lines), ["input 2026-W21", "change 2026-W21"])
lines = run(date("10:00", kind="time"), FOCUS, ["alt+ArrowDown", "ArrowDown", "Enter"])
expect("a time", events(lines), ["input 11:00", "change 11:00"])
lines = run(date("10:00", "step=900", kind="time"), FOCUS, ["alt+ArrowDown", "ArrowRight", "ArrowDown", "Enter"])
expect("a minute step", events(lines), ["input 10:15", "change 10:15"])

# A finger: a tap anywhere opens it, a tap chooses.
lines = run(date("2026-05-10"), "", steps=[finger(1, 30, 12), finger(2, 207, 173)])
expect("a date by a finger", events(lines), ["input 2026-05-15", "change 2026-05-15"])
lines = run(date("2026-05", kind="month"), "", steps=[finger(1, 30, 12), finger(2, 103, 177)])
expect("a month by a finger", events(lines), ["input 2026-06", "change 2026-06"])
lines = run(date("2026-W20", kind="week"), "", steps=[finger(1, 30, 12), finger(2, 55, 205)])
expect("a week by a finger", events(lines), ["input 2026-W21", "change 2026-W21"])
lines = run(date("10:00", kind="time"), "", steps=[finger(1, 30, 12), finger(2, 87, 97), finger(3, 400, 400)])
expect("a time by a finger", events(lines), ["input 11:00", "change 11:00"])
lines = run(date("2026-05-10T10:00", kind="datetime-local"), "",
            steps=[finger(1, 30, 12), finger(2, 207, 173), finger(3, 400, 400)])
expect("a date and time by a finger", events(lines), ["input 2026-05-15T10:00", "change 2026-05-15T10:00"])
lines = run(date("2026-05-10"), "", steps=[finger(1, 30, 12), "touch:2,200,200,down", "touch:2,100,200,move",
                                           "touch:2,100,200,up", finger(3, 207, 173)])
expect("a swipe turns a month", events(lines), ["input 2026-06-19", "change 2026-06-19"])

# The listeners take the input away, or change it, while it is open.
for name, change in [("removed", '$("a").remove()'), ("retyped", '$("a").type="text"'),
                     ("disabled", '$("a").disabled=true'), ("value", '$("a").value="2030-01-01"'),
                     ("narrowed", '$("a").max="2026-05-01"'), ("reopened", '$("a").showPicker&&$("a").showPicker()'),
                     ("replaced", '$("f").innerHTML="<input type=date id=a>"')]:
    lines = run(date("2026-05-10"),
                FOCUS + ';document.addEventListener("input",function(){try{%s}catch(e){}})' % change,
                ["alt+ArrowDown", "ArrowRight", "ArrowRight", "Escape", "alt+ArrowDown", "Enter"])
    expect("the listener: " + name, lines[:2], ["keydown ArrowDown", "input 2026-05-11"])

# showPicker(): its errors, and it opens with an activation.
body = date("2026-05-10") + '<input type=date id=d disabled><button id=b>b</button>'
script = ('function T(i){try{$(i).showPicker();L("ok")}catch(e){L(e.name+": "+e.message)}}'
          'T("a");T("d");$("b").onclick=function(){T("a")}')
lines = run(body, script, steps=["click:10,58"])
message = "Failed to execute 'showPicker' on 'HTMLInputElement': HTMLInputElement::showPicker() "
expect("showPicker's errors", lines[:3],
       ["NotAllowedError: " + message + "requires user activation.",
        "InvalidStateError: " + message + "cannot be used on immutable controls.", "ok"])
lines = run(date("2026-05-10") + '<button id=b>b</button>', '$("b").onclick=function(){$("a").showPicker()}',
            steps=["click:10,34", "click:207,173"])
expect("showPicker opens", events(lines), ["input 2026-05-15", "change 2026-05-15"])
with open(os.path.join(work, "inner.html"), "w") as out:
    out.write('<!DOCTYPE html><style>body{margin:0}input{display:block;width:200px;height:24px}</style><input type=date id=a><button onclick="try{a.showPicker();'
              'parent.postMessage(\'ok\',\'*\')}catch(e){parent.postMessage(e.name,\'*\')}">b</button>')
lines = run('<iframe sandbox="allow-scripts" src="inner.html" style="border:0;display:block"></iframe>',
            'onmessage=function(e){L(e.data)}', steps=["click:10,34"])
expect("showPicker in another origin's frame", lines, ["SecurityError"])

# The calendar is drawn: the chosen day's ground.
picture = os.path.join(work, "open.ppm")
run(date("2026-05-10"), FOCUS, ["alt+ArrowDown"], output=picture)
expect("the chosen day is drawn", pixels(picture, (0x19, 0x67, 0xd2)) > 500, True)
for language in ["de_DE.UTF-8", "ja_JP.UTF-8"]:
    run(date("2026-12-24"), FOCUS, ["alt+ArrowDown"], language=language,
        output=os.path.join(work, "open-%s.ppm" % language[:2]))
for kind, value in [("month", "2026-05"), ("week", "2026-W20"), ("time", "13:30"), ("datetime-local", "2026-05-10T10:00")]:
    run(date(value, kind=kind), FOCUS, ["alt+ArrowDown"], output=os.path.join(work, "open-%s.ppm" % kind))
run(date("2026-05-10"), "", steps=["click:190,12", "click:135,51"], output=os.path.join(work, "open-years.ppm"))

print("browser-date-picker-host-test: " + ("PASS" if failures == 0 else "FAIL"))
sys.exit(1 if failures else 0)
PY
