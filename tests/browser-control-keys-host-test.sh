#!/bin/sh
# Checks on the Linux host that the keys move and select in a text control: the arrows, Home and End with Shift and
# Control, the lines of a textarea (with the column the arrows up and down keep, and the place at the end of a line
# that wraps), the selection Tab makes, and what select and selectionchange tell of them.  The selections expected
# are what Chromium does with the same keys, written out by hand.  The textarea's face is the tree's JetBrains Mono
# (9.6px a character at 16px), so in 85px its lines are "one two", "alpha ", "beta ", "gamma ", "delta", "end".
# Last line: browser-control-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-control-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-control-keys}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-control-keys-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)
cp "$root/userland/desktop/fonts/jetbrains-mono/JetBrainsMono-Regular.ttf" "$work/web.ttf" || exit 1

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

# The state of the focused control at each key's release ("id start-end", " f" or " b" after a selection), with the
# select and selectionchange events heard after it.
def keys(body, script, names, *args):
    with open(os.path.join(work, "page.html"), "w") as out:
        out.write('<!DOCTYPE html><html><head><meta charset="utf-8"><style>@font-face{font-family:W;src:url(web.ttf)}'
                  'body{margin:0}input,textarea{display:block;border:0;padding:0;margin:0;font:16px W,sans-serif;'
                  'width:200px}textarea{width:85px;height:80px}</style></head><body>%s<script>'
                  'function S(){var e=document.activeElement,s=e.selectionStart;if(s===undefined||s===null)return e.id+" null";'
                  'var n=e.selectionEnd,d=s===n?"":(e.selectionDirection==="backward"?" b":" f");return e.id+" "+s+"-"+n+d;}'
                  '%s;document.addEventListener("keyup",function(){console.log("K "+S())},true);'
                  '["select","selectionchange"].forEach(function(t){document.addEventListener(t,function(v){'
                  'if(v.target.id)console.log("E "+t)},true)});</script></body></html>' % (body, script))
    result = subprocess.run([browser, "--run"] + list(args) + ["--key=" + ",".join(names), "--width=480",
                            "--height=360", "page.html"], cwd=work, capture_output=True, text=True,
                            errors="replace", timeout=60)
    if result.returncode != 0:
        print("the browser exits %d: %s" % (result.returncode, result.stderr[-800:]))
    states = []
    events = []
    for line in result.stdout.splitlines():
        if line.startswith("K "):
            states.append(line[2:])
            events.append([])
        elif line.startswith("E ") and events:
            events[-1].append(line[2:])
    return states, events, result.stdout

# keys() for a textarea: the lines are walked as they are drawn, so a click below the control has the page painted
# first, and the control is focused and its selection set from that click.
def lines(body, script, names):
    return keys(body, 'document.addEventListener("click",function(){%s})' % script, names, "--click=300,300")

def expect(what, got, wanted):
    check(got == wanted, "%s (%s)" % (what, "as expected" if got == wanted else "got %s, expected %s" % (got, wanted)))

def field(value, extra=""):
    return '<input id=i %s value="%s">' % (extra, value)

def focus(start, end, direction="none", name="i"):
    return 'var e=document.getElementById("%s");e.focus();e.setSelectionRange(%d,%d,"%s")' % (name, start, end, direction)

BOTH = ["select", "selectionchange"]
CHANGE = ["selectionchange"]

# A field: Shift grows and shrinks a selection at its caret, an arrow without it goes to the selection's side.
states, events, _ = keys(field("hello big, world"), focus(5, 5),
    ["shift+ArrowRight", "shift+ArrowRight", "shift+ArrowLeft", "shift+ArrowLeft", "shift+ArrowLeft", "ArrowLeft",
     "shift+End", "ArrowRight", "shift+Home", "ArrowLeft", "ArrowLeft"])
expect("Shift and the arrows in a field", states,
    ["i 5-6 f", "i 5-7 f", "i 5-6 f", "i 5-5", "i 4-5 b", "i 4-4", "i 4-16 f", "i 16-16", "i 0-16 b", "i 0-0", "i 0-0"])
expect("select and selectionchange once for each change, none for a key that changes nothing", events,
    [BOTH, BOTH, BOTH, CHANGE, BOTH, CHANGE, BOTH, CHANGE, BOTH, CHANGE, []])

# The other way from a backward selection, and past the anchor.
states, _, _ = keys(field("hello big, world"), focus(0, 10, "backward"), ["shift+End"])
expect("Shift+End turns a backward selection forward", states, ["i 10-16 f"])
states, events, _ = keys(field("hello big, world"), focus(3, 6), ["shift+Home", "shift+ArrowUp", "shift+ArrowDown"])
expect("Shift+Home, then Shift+Up and Shift+Down in a field", states, ["i 0-3 b", "i 0-3 b", "i 3-16 f"])
expect("Shift+Up at the start says nothing", events, [BOTH, [], BOTH])
states, _, _ = keys(field("hello big, world"), focus(5, 5), ["ArrowUp", "ArrowDown"])
expect("Up and Down in a field go to its ends", states, ["i 0-0", "i 16-16"])

# Words.
states, _, _ = keys(field("hello big, world"), focus(0, 0),
    ["ctrl+ArrowRight", "ctrl+ArrowRight", "ctrl+ArrowRight", "ctrl+shift+ArrowLeft"])
expect("Control and the arrows go by words", states, ["i 5-5", "i 9-9", "i 10-10", "i 9-10 b"])

# A textarea's lines.
area = '<textarea id=t>one two\nalpha beta gamma delta\nend</textarea>'
states, _, _ = lines(area, focus(12, 12, name="t"),
    ["shift+ArrowDown", "shift+ArrowDown", "shift+ArrowUp", "Home", "End", "ArrowUp", "ArrowDown", "shift+Home"])
expect("Shift+Down, Home and End in a textarea, the end of a wrapped line kept", states,
    ["t 12-18 f", "t 12-23 f", "t 12-18 f", "t 14-14", "t 19-19", "t 13-13", "t 19-19", "t 14-19 b"])
states, _, _ = lines(area, focus(16, 16, name="t"), ["End", "Home"])
expect("Home goes to the start of the line End left the caret on", states, ["t 19-19", "t 14-14"])
states, _, output = lines(area, focus(7, 7, name="t") +
    ';document.addEventListener("keyup",function(){console.log("T "+(e.scrollTop>0))})',
    ["ctrl+End", "ctrl+Home", "ctrl+shift+End"])
expect("Control with Home and End goes to the value's ends", states, ["t 34-34", "t 0-0", "t 0-34 f"])
expect("a textarea scrolls to the caret's line",
    [line[2:] for line in output.splitlines() if line.startswith("T ")], ["true", "false", "true"])
states, _, _ = lines(area, focus(0, 34, "backward", name="t"), ["shift+End"])
expect("Shift+End from the start of a selection ends at the first line's end", states, ["t 7-34 b"])
states, _, _ = lines(area, focus(7, 7, name="t"),
    ["ArrowDown", "ArrowDown", "ArrowDown", "ArrowDown", "ArrowDown", "ArrowDown",
     "ArrowUp", "ArrowUp", "ArrowUp", "ArrowUp", "ArrowUp", "ArrowUp"])
expect("the arrows up and down keep their column over shorter lines", states,
    ["t 14-14", "t 19-19", "t 25-25", "t 30-30", "t 34-34", "t 34-34",
     "t 30-30", "t 25-25", "t 19-19", "t 14-14", "t 7-7", "t 0-0"])
states, _, _ = lines(area, focus(16, 16, name="t"), ["End", "ArrowRight", "ArrowLeft", "End"])
expect("an arrow along the line leaves the end of a wrapped line", states, ["t 19-19", "t 20-20", "t 19-19", "t 25-25"])
states, _, _ = keys(area, "var e=document.getElementById('t')", ["Home"], "--click=80,53")
expect("a press past the end of a wrapped line leaves the caret on that line", states, ["t 14-14"])

# A wrap inside a word of no spaces keeps the line's last character.
states, _, _ = lines('<textarea id=t>\u3042\u3044\u3046\u3048\u304a\u304b\u304d\u304f\u3051\u3053</textarea>',
    focus(0, 0, name="t"), ["shift+End", "shift+End", "ArrowRight", "shift+End"])
expect("Shift+End takes a wrapped line's last character", states, ["t 0-5 f", "t 0-5 f", "t 5-5", "t 5-10 f"])
_, _, output = lines(area, focus(12, 12, name="t") +
    ';e.addEventListener("input",function(){console.log("V "+e.value.slice(14,21))})', ["ArrowDown", "End", "X"])
expect("a character typed after End goes before the wrap",
    [line for line in output.splitlines() if line.startswith("V ")], ["V beta Xg"])

# Tab selects a field's value; a textarea keeps its selection, a disabled field is passed.
page = (field("hello") + '<input id=p type=password value="abc def ghi"><input id=n type=number value=12345>'
        '<textarea id=t>one two</textarea><input id=r readonly value="ro"><input id=d disabled value="dd">'
        '<input id=x value="last">')
script = ('document.getElementById("t").setSelectionRange(2,4);'
          'document.addEventListener("keyup",function(){console.log("V "+document.activeElement.value)})')
states, events, output = keys(page, script, ["Tab", "Tab", "Tab", "ArrowDown", "7", "Tab", "Tab", "Tab"])
expect("Tab selects a field's value, a read-only one's too", [states[0], states[1], states[5], states[6], states[7]],
    ["i 0-5 f", "p 0-11 f", "t 2-4 f", "r 0-2 f", "x 0-4 f"])
values = [line[2:] for line in output.splitlines() if line.startswith("V ")]
expect("a number's value is selected, and Down steps it and places the caret at the end", values[3:5], ["12344", "123447"])
expect("Tab into a field tells of its selection", events[0], BOTH)

# Tab selects before the field hears of the focus, so what its focus listener does stays.
for value, listener, typed, wanted, what in (
        ("", 'i.value="+81 "', "9", ["+81 9", "i 5-5"], "a value the listener puts in"),
        ("(__) ____", "i.setSelectionRange(1,1)", "x", ["(x__) ____", "i 2-2"], "a caret the listener places"),
        ("hello", 'var j=document.getElementById("j");j.focus()', "x", ["kexep me", "j 3-3"],
         "a field the listener moves the focus to, its caret kept")):
    states, _, output = keys(field(value) + '<input id=j value="keep me">',
        'document.getElementById("j").setSelectionRange(2,2);var i=document.getElementById("i");'
        'i.addEventListener("focus",function(){%s});'
        'document.addEventListener("keyup",function(){console.log("V "+document.activeElement.value)})' % listener,
        ["Tab", typed])
    values = [line[2:] for line in output.splitlines() if line.startswith("V ")]
    expect("Tab keeps %s" % what, [values[-1], states[-1]], wanted)

# What a selection takes.
for names, wanted in ((["x"], ["hxlo", "i 2-2"]), (["Backspace"], ["hlo", "i 1-1"]), (["Delete"], ["hlo", "i 1-1"])):
    states, _, output = keys(field("hello"), focus(1, 3) +
        ';document.addEventListener("keyup",function(){console.log("V "+e.value)})', names)
    values = [line[2:] for line in output.splitlines() if line.startswith("V ")]
    expect("%s over a selection" % names[0], [values[0], states[0]], wanted)
states, _, output = keys(field("abcde", "maxlength=5"), focus(1, 3) +
    ';document.addEventListener("keyup",function(){console.log("V "+e.value)})', ["x", "y", "z"])
values = [line[2:] for line in output.splitlines() if line.startswith("V ")]
expect("maxlength counts what the selection gives back", values, ["axde", "axyde", "axyde"])

# A password goes by its ends and stays in its field.
states, _, output = keys('<input id=i type=password value="abc def ghi">', focus(11, 11) +
    ';["copy","cut"].forEach(function(t){document.addEventListener(t,function(){console.log("C "+t)})});'
    'document.addEventListener("keyup",function(){console.log("V "+e.value)})',
    ["ctrl+shift+ArrowLeft", "ctrl+c", "ctrl+x"])
expect("Control+Shift+Left takes all of a password", states[0], "i 0-11 b")
expect("a password is neither copied nor cut",
    [line for line in output.splitlines() if line.startswith("C ") or line.startswith("V ")],
    ["V abc def ghi"] * 3)

# Read-only fields and a canceled keydown move nothing.
states, _, _ = keys(field("read only text", "readonly"), focus(3, 3), ["shift+ArrowRight", "Home", "End"])
expect("a read-only field's selection does not move by the keys", states, ["i 3-3", "i 3-3", "i 3-3"])
states, events, _ = keys(field("hello"), focus(2, 2) +
    ';document.addEventListener("keydown",function(v){v.preventDefault()})', ["shift+ArrowRight", "End"])
expect("a canceled keydown moves nothing", states, ["i 2-2", "i 2-2"])
expect("and says nothing", events, [[], []])

# Control+A.
states, events, _ = keys(field("hello"), focus(2, 2), ["ctrl+a", "ctrl+a"])
expect("Control+A selects all", states, ["i 0-5 f", "i 0-5 f"])
expect("and tells of it once", events, [BOTH, []])

# A line set from the right turns the arrows along it.
for value in ("abc", "\u05d0\u05d1\u05d2"):
    states, _, _ = keys(field(value, "dir=rtl"), focus(0, 0), ["ArrowLeft", "ArrowRight", "shift+ArrowLeft", "End",
                        "Home"])
    expect("the arrows in a field set from the right (%s)" % ascii(value), states,
        ["i 1-1", "i 0-0", "i 0-1 f", "i 3-3", "i 0-0"])
states, _, _ = lines('<textarea id=t dir=auto>\u05d0\u05d1\u05d2\nabc</textarea>', focus(1, 1, name="t"),
    ["ArrowLeft", "ArrowRight", "ArrowDown", "Home", "ArrowRight"])
expect("a textarea's arrows follow the caret's paragraph", [states[0], states[1], states[3], states[4]],
    ["t 2-2", "t 1-1", "t 4-4", "t 5-5"])

# Clusters go whole.
for value, length, what in (("\U0001f468\u200d\U0001f469\u200d\U0001f467a", 8, "an emoji sequence"),
                            ("\u0915\u093fa", 2, "a Devanagari cluster")):
    states, _, _ = keys(field(value), focus(0, 0), ["shift+ArrowRight"])
    expect("Shift+Right takes %s" % what, states, ["i 0-%d f" % length])

if failures == 0:
    print("browser-control-keys-host-test: PASS")
else:
    print("browser-control-keys-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
