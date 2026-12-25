#!/bin/sh
# Checks on the Linux host that ArrowUp and ArrowDown step an <input type=number>
# control: value stepping with min/max/step/step=any/decimals, event order and
# types (keydown -> cancelable InputEvent beforeinput -> plain Event input ->
# plain Event change), modifier keys, PageUp no-op, caret placement at end,
# no duplicate change on Tab, and safety when beforeinput/input mutates or
# removes the element.
# Last line: browser-number-keys-host-test: PASS or FAIL.
#   BROWSER=path/to/browser sh tests/browser-number-keys-host-test.sh [WORK_DIR]
# Copyright (C) 2026 Awe Morris; SPDX-License-Identifier: Zlib
set -u
cd "$(dirname -- "$0")/.."
root=$(pwd)
browser=${BROWSER:-$root/build/browser-linux/bin/browser}
work=${1:-$root/build/tmp/browser-number-keys}
python=${PYTHON:-/usr/bin/python3}
[ -x "$browser" ] || { echo "browser-number-keys-host-test: FAIL (build)"; exit 1; }
mkdir -p "$work" || exit 1
work=$(cd "$work" && pwd)

"$python" -I - "$work" "$browser" <<'PY'
import os, subprocess, sys

work, browser = sys.argv[1], sys.argv[2]
failures = 0

def check(ok, what):
    global failures
    print(("ok: " if ok else "FAIL: ") + what)
    if not ok:
        failures += 1

def expect(what, got, wanted):
    check(got == wanted, "%s (%s)" % (what, "as expected" if got == wanted else "got %s, expected %s" % (got, wanted)))

def run_page(html, keys):
    path = os.path.join(work, "page.html")
    with open(path, "w") as out:
        out.write(html)
    res = subprocess.run([browser, "--run", "--key=" + ",".join(keys), "--width=480", "--height=360", path],
                         cwd=work, capture_output=True, text=True, errors="replace", timeout=60)
    if res.returncode != 0:
        print("browser exited %d: %s" % (res.returncode, res.stderr[-800:]))
    return [line[4:] for line in res.stdout.splitlines() if line.startswith("CHK ")]

def run_num(extra, keys):
    html = (
        '<!DOCTYPE html><input id=n type=number value=12345><input id=x value=q><script>'
        'for(const t of ["keydown","beforeinput","input","change","select"])'
        'n.addEventListener(t,e=>console.log("CHK "+t+" "+n.value+" "+(e.inputType||"")+" "+(e.key||"")+" "+e.constructor.name+" "+e.bubbles+e.cancelable));'
        '%s</script>' % extra
    )
    return run_page(html, keys)

def run_step(setup, keys):
    html = (
        '<!DOCTYPE html><input id=i type=number value=5 step=2 min=1 max=8><script>'
        'for(const t of ["keydown","input","change"])'
        'i.addEventListener(t,function(e){console.log("CHK "+t+"|"+i.value+"|"+(e.inputType||""))});'
        'i.focus();'
        'function T(a){i.disabled=i.readOnly=false;for(const k of ["min","max","step"])i.removeAttribute(k);'
        'i.value="";for(const k in a)k=="v"?i.value=a[k]:i[k]=a[k];i.focus()}'
        'i.addEventListener("keydown",function(e){if(window.X)e.preventDefault()});'
        '%s</script>' % setup
    )
    return run_page(html, keys)

# Event order, event types, caret at end, and selection cleared.
expect("ArrowDown steps and puts caret at end",
    run_num("", ["Tab", "ArrowDown", "7"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowDown KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
        "input 12344   Event truefalse",
        "change 12344   Event truefalse",
        "keydown 12344  7 KeyboardEvent truetrue",
        "beforeinput 12344 insertText  InputEvent truetrue",
        "input 123447 insertText  InputEvent truefalse",
    ])

expect("ArrowUp after caret move still places caret at end",
    run_num("", ["Tab", "ArrowRight", "ArrowLeft", "ArrowUp", "7"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowRight KeyboardEvent truetrue",
        "keydown 12345  ArrowLeft KeyboardEvent truetrue",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
        "input 12346   Event truefalse",
        "change 12346   Event truefalse",
        "keydown 12346  7 KeyboardEvent truetrue",
        "beforeinput 12346 insertText  InputEvent truetrue",
        "input 123467 insertText  InputEvent truefalse",
    ])

# Modifiers and PageUp.
for mod in ("shift+ArrowUp", "ctrl+ArrowUp", "alt+ArrowUp"):
    expect("%s steps" % mod,
        run_num("", ["Tab", mod]),
        [
            "select 12345   Event truefalse",
            "keydown 12345  ArrowUp KeyboardEvent truetrue",
            "beforeinput 12345 insertText  InputEvent truetrue",
            "input 12346   Event truefalse",
            "change 12346   Event truefalse",
        ])

expect("PageUp does not step",
    run_num("", ["Tab", "PageUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  PageUp KeyboardEvent truetrue",
    ])

# No duplicate change on Tab after stepping.
expect("typing then ArrowUp then Tab does not duplicate change",
    run_num("", ["Tab", "9", "ArrowUp", "Tab"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  9 KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
        "input 9 insertText  InputEvent truefalse",
        "keydown 9  ArrowUp KeyboardEvent truetrue",
        "beforeinput 9 insertText  InputEvent truetrue",
        "input 10   Event truefalse",
        "change 10   Event truefalse",
        "keydown 10  Tab KeyboardEvent truetrue",
    ])

expect("ArrowUp twice then Tab does not duplicate change",
    run_num("", ["Tab", "ArrowUp", "ArrowUp", "Tab"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
        "input 12346   Event truefalse",
        "change 12346   Event truefalse",
        "keydown 12346  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12346 insertText  InputEvent truetrue",
        "input 12347   Event truefalse",
        "change 12347   Event truefalse",
        "keydown 12347  Tab KeyboardEvent truetrue",
    ])

# Cancellation and handler mutations.
expect("canceled beforeinput leaves value unchanged",
    run_num("n.addEventListener('beforeinput',e=>e.preventDefault());", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
    ])

expect("canceled keydown leaves value unchanged",
    run_num("n.addEventListener('keydown',e=>e.preventDefault());", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
    ])

expect("beforeinput setting value still commits stepped value",
    run_num("n.addEventListener('beforeinput',()=>{n.value=50});", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
        "input 12346   Event truefalse",
        "change 12346   Event truefalse",
    ])

expect("beforeinput removing element skips input and change safely",
    run_num("n.addEventListener('beforeinput',()=>{n.remove()});", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
    ])

expect("input setting value is seen by change",
    run_num("n.addEventListener('input',()=>{n.value=50});", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
        "input 12346   Event truefalse",
        "change 50   Event truefalse",
    ])

expect("beforeinput changing type still commits stepped value",
    run_num("n.addEventListener('beforeinput',()=>{n.type='text'});", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
        "input 12346   Event truefalse",
        "change 12346   Event truefalse",
    ])

expect("beforeinput disabling element still commits stepped value",
    run_num("n.addEventListener('beforeinput',()=>{n.disabled=true});", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
        "beforeinput 12345 insertText  InputEvent truetrue",
        "input 12346   Event truefalse",
        "change 12346   Event truefalse",
    ])

# Read-only, disabled, and at-bound emit keydown only.
expect("readOnly emits keydown only",
    run_num("n.readOnly=true;", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
    ])

expect("at max bound emits keydown only",
    run_num("n.max=12345;", ["Tab", "ArrowUp"]),
    [
        "select 12345   Event truefalse",
        "keydown 12345  ArrowUp KeyboardEvent truetrue",
    ])

# Stepping arithmetic cases.
expect("initial min=1 max=8 step=2 value=5",
    run_step("", ["ArrowUp", "ArrowUp", "ArrowDown"]),
    ["keydown|5|", "input|7|", "change|7|", "keydown|7|", "keydown|7|", "input|5|", "change|5|"])

expect("empty value steps to 1",
    run_step('T({"v":""});', ["ArrowUp"]),
    ["keydown||", "input|1|", "change|1|"])

expect("empty value with min=3 steps to 3",
    run_step('T({"v":"","min":"3"});', ["ArrowUp"]),
    ["keydown||", "input|3|", "change|3|"])

expect("unaligned 5.5 snaps to 6 then 5",
    run_step('T({"v":"5.5"});', ["ArrowUp", "ArrowDown"]),
    ["keydown|5.5|", "input|6|", "change|6|", "keydown|6|", "input|5|", "change|5|"])

expect("min=0 max=10 step=3 from 1",
    run_step('T({"v":"1","min":"0","max":"10","step":"3"});', ["ArrowUp", "ArrowUp", "ArrowUp", "ArrowUp", "ArrowDown"]),
    ["keydown|1|", "input|3|", "change|3|", "keydown|3|", "input|6|", "change|6|",
     "keydown|6|", "input|9|", "change|9|", "keydown|9|", "keydown|9|", "input|6|", "change|6|"])

expect("step=any steps by 1",
    run_step('T({"v":"5","step":"any"});', ["ArrowUp"]),
    ["keydown|5|", "input|6|", "change|6|"])

expect("step=any keeps the fraction and does not align to min",
    run_step('T({"v":"2.25","min":"1.5","max":"4","step":"any"});', ["ArrowUp", "ArrowUp"]),
    ["keydown|2.25|", "input|3.25|", "change|3.25|", "keydown|3.25|", "input|4|", "change|4|"])

expect("above an unaligned max: down goes to max itself",
    run_step('T({"v":"20","min":"0","max":"10","step":"3"});', ["ArrowDown", "ArrowDown"]),
    ["keydown|20|", "input|10|", "change|10|", "keydown|10|", "input|9|", "change|9|"])

expect("empty value with min=3 goes down to 3",
    run_step('T({"v":"","min":"3"});', ["ArrowDown"]),
    ["keydown||", "input|3|", "change|3|"])

expect("above max: up is no-op, down clamps to max",
    run_step('T({"v":"20","max":"10"});', ["ArrowUp", "ArrowDown"]),
    ["keydown|20|", "keydown|20|", "input|10|", "change|10|"])

expect("decimal step 0.1 avoids binary noise",
    run_step('T({"v":"0.1","step":"0.1"});', ["ArrowUp", "ArrowUp"]),
    ["keydown|0.1|", "input|0.2|", "change|0.2|", "keydown|0.2|", "input|0.3|", "change|0.3|"])

expect("min > max: up moves to min",
    run_step('T({"v":"5","min":"9","max":"2"});', ["ArrowUp"]),
    ["keydown|5|", "input|9|", "change|9|"])

if failures == 0:
    print("browser-number-keys-host-test: PASS")
else:
    print("browser-number-keys-host-test: FAIL (%d)" % failures)
    sys.exit(1)
PY
